#include "registry.h"

#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"

// '_' cannot appear in a hex id, so this never collides with a board.
#define KEY_TOTAL "_total"

static nvs_handle_t s_nvs;
static uint32_t s_total;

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
