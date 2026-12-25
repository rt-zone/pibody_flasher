#include "registry.h"

#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

// '_' cannot appear in a hex id, so this never collides with a board.
#define KEY_TOTAL "_total"

static nvs_handle_t s_nvs;
static uint32_t s_total;
static nvs_handle_t s_stats_nvs;
static stats_t s_stats;
static SemaphoreHandle_t s_stats_lock;
static bool s_stats_dirty;

esp_err_t registry_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        return err;  // not erased automatically: that would lose the count
    }
    err = nvs_open("boards", NVS_READWRITE, &s_nvs);
    if (err == ESP_OK && nvs_get_u32(s_nvs, KEY_TOTAL, &s_total) != ESP_OK) {
        s_total = 0;
    }
    if (err == ESP_OK) {
        s_stats_lock = xSemaphoreCreateMutex();
        err = nvs_open("stats", NVS_READWRITE, &s_stats_nvs);
        size_t size = sizeof(s_stats);
        // A missing or odd-sized blob means a fresh start.
        if (nvs_get_blob(s_stats_nvs, "days", &s_stats, &size) != ESP_OK || size != sizeof(s_stats) ||
            s_stats.count > STATS_DAYS) {
            memset(&s_stats, 0, sizeof(s_stats));
        }
    }
    return err;
}

int registry_total(void) { return s_total; }

int registry_add(const char *uid, bool *repeat)
{
    // NVS keys hold 15 characters; the id's leading byte is the same for one
    // flash manufacturer, so the tail is what identifies the board.
    size_t len = strlen(uid);
    const char *key = len > 14 ? uid + len - 14 : uid;
    uint32_t n;
    *repeat = nvs_get_u32(s_nvs, key, &n) == ESP_OK;
    if (*repeat) {
        return n;
    }
    n = s_total + 1;
    if (nvs_set_u32(s_nvs, key, n) != ESP_OK || nvs_set_u32(s_nvs, KEY_TOTAL, n) != ESP_OK ||
        nvs_commit(s_nvs) != ESP_OK) {
        return -1;
    }
    s_total = n;
    return n;
}

void registry_clear(void)
{
    nvs_erase_all(s_nvs);
    nvs_commit(s_nvs);
    s_total = 0;
}

static void stats_lock(void) { xSemaphoreTake(s_stats_lock, portMAX_DELAY); }

static void stats_changed(void)
{
    s_stats_dirty = true;
    xSemaphoreGive(s_stats_lock);
}

void registry_count_board(uint32_t date, int flash_s)
{
    stats_lock();
    stats_board(&s_stats, date, flash_s, esp_timer_get_time() / 1000);
    stats_changed();
}

void registry_count_error(uint32_t date)
{
    stats_lock();
    stats_error(&s_stats, date);
    stats_changed();
}

void registry_set_date(uint32_t date)
{
    stats_lock();
    stats_set_date(&s_stats, date);
    stats_changed();
}

void registry_get_stats(stats_t *out)
{
    if (!s_stats_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    stats_lock();
    *out = s_stats;
    xSemaphoreGive(s_stats_lock);
}

void registry_flush(void)
{
    static stats_t copy;
    if (!s_stats_lock) {
        return;
    }
    stats_lock();
    const bool dirty = s_stats_dirty;
    s_stats_dirty = false;
    copy = s_stats;
    xSemaphoreGive(s_stats_lock);
    if (dirty && (nvs_set_blob(s_stats_nvs, "days", &copy, sizeof(copy)) != ESP_OK ||
                  nvs_commit(s_stats_nvs) != ESP_OK)) {
        s_stats_dirty = true;  // try again on the next call
    }
}
