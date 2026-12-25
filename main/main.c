// Stand-alone Pico W flasher. See ../README.md.
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "clock.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "flasher.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "logstore.h"
#include "registry.h"
#include "touch.h"
#include "ui.h"

static const char *TAG = "main";

static const char *volatile s_notice = "Запуск";
static const char *volatile s_notice2 = "";

// Requests from the service console, carried out by the UI task, which owns I2C.
typedef struct {
    uint32_t date;
    int h, mi, s;
    volatile bool pending;
} time_request_t;
static time_request_t s_set_time;
static volatile int s_test_x = -1, s_test_y;
static volatile ui_screen_t s_screen;
static volatile bool s_ask_date;  // open the date screen if the date is unknown

#define DEFAULT_DATE 20270101
#define PWR_OFF_MS 2000
#define BOOT_CLEAR_MS 7000

static void clear_count(void)
{
    ESP_LOGW(TAG, "count cleared, was %d", registry_total());
    registry_clear();
    flasher_clear_session();
}

static uint32_t today_or_guess(const stats_t *st)
{
    if (clock_date()) {
        return clock_date();
    }
    // After a power cut: the last day worked, but not before the default.
    uint32_t guess = DEFAULT_DATE;
    for (uint32_t i = 0; i < st->count; i++) {
        if (st->days[i].date > guess) {
            guess = st->days[i].date;
        }
    }
    return guess;
}

static void handle_tap(ui_model_t *nav, ui_button_t button, const stats_t *st)
{
    switch (ui_tap(nav, button, today_or_guess(st))) {
    case BTN_CONFIRM:
        clear_count();
        break;
    case BTN_DATE_OK:
        // Morning, so that a long shift does not run past midnight.
        if (nav->date != clock_date() && clock_set(nav->date, 9, 0, 0) == ESP_OK) {
            registry_set_date(nav->date);
        }
        ESP_LOGI(TAG, "date set to %u", (unsigned)nav->date);
        break;
    default:
        break;
    }
}

static void handle_keys(int64_t now)
{
    static int64_t pwr_since, boot_since;
    static bool pwr_seen_up;  // the press that switched the board on does not count
    static bool cleared;

    if (!board_key_pwr()) {
        if (pwr_since && pwr_seen_up) {
            ESP_LOGI(TAG, "restart by the PWR key");
            registry_flush();
            vTaskDelay(pdMS_TO_TICKS(300));  // let the log reach the flash
            esp_restart();
        }
        pwr_since = 0;
        pwr_seen_up = true;
    } else if (!pwr_since) {
        pwr_since = now;
    } else if (now - pwr_since > PWR_OFF_MS && pwr_seen_up) {
        ESP_LOGI(TAG, "power off");
        registry_flush();
        board_power_off();
        pwr_seen_up = false;  // still running on USB power: do not restart on release
    }

    if (!board_key_boot()) {
        boot_since = 0;
        cleared = false;
    } else if (!boot_since) {
        boot_since = now;
    } else if (now - boot_since > BOOT_CLEAR_MS && !cleared) {
        cleared = true;
        clear_count();
    }
}

static void fill_stats(ui_model_t *m, const stats_t *st)
{
    m->today = stats_get(st, clock_date());
    m->stats_total = stats_total(st);
    m->pages = (st->count + UI_DAYS_PER_PAGE - 1) / UI_DAYS_PER_PAGE;
    for (int i = 0; i < UI_DAYS_PER_PAGE; i++) {
        const uint32_t k = m->page * UI_DAYS_PER_PAGE + i;
        if (k < st->count) {
            m->days[i] = st->days[k];
        }
    }
}

static void ui_task(void *arg)
{
    uint16_t *fb = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_SPIRAM);
    assert(fb);
    static ui_model_t shown, m, nav;
    static stats_t st;
    memset(&shown, 0xFF, sizeof(shown));
    ui_button_t held = BTN_NONE;
    int64_t last_frame = 0, clock_at = 0;
    ui_drums_t drums;
    ui_drums_reset(&drums);

    for (;;) {
        const int64_t now = esp_timer_get_time() / 1000;
        if (now >= clock_at) {
            clock_poll();
            clock_at = now + 5000;
        }
        if (s_ask_date) {
            s_ask_date = false;
            if (!clock_date()) {
                registry_get_stats(&st);
                ui_tap(&nav, BTN_DATE, today_or_guess(&st));
            }
        }

        if (s_set_time.pending) {
            s_set_time.pending = false;
            if (clock_set(s_set_time.date, s_set_time.h, s_set_time.mi, s_set_time.s) == ESP_OK) {
                registry_set_date(s_set_time.date);
            }
        }

        registry_get_stats(&st);
        if (s_test_x >= 0) {
            handle_tap(&nav, ui_hit(nav.screen, s_test_x, s_test_y), &st);
            s_test_x = -1;
        }
        // Buttons act as soon as they are touched: waiting for the finger to be
        // lifted from the same button loses taps on a screen this small.
        touch_event_t e;
        while (touch_next(&e)) {
            if (!e.down) {
                held = BTN_NONE;
                continue;
            }
            if (nav.screen == SCREEN_DATE && ui_drums_press(&drums, e.x, e.y)) {
                continue;
            }
            held = ui_hit(nav.screen, e.x, e.y);
            ESP_LOGI(TAG, "touch %d,%d: screen %d button %d", e.x, e.y, nav.screen, held);
            handle_tap(&nav, held, &st);
        }
        if (nav.screen == SCREEN_DATE) {
            int y;
            const bool down = touch_now(&y);
            ui_drums_update(&drums, &nav, down, y, now - last_frame);
        } else {
            ui_drums_reset(&drums);
        }
        last_frame = now;

        memset(&m, 0, sizeof(m));  // padding too: compared with memcmp
        flasher_get_model(&m);
        m.notice = s_notice;
        m.notice2 = s_notice2;
        m.screen = nav.screen;
        m.page = nav.page;
        if (nav.screen == SCREEN_DATE) {
            m.date = nav.date;
            memcpy(m.drum_px, nav.drum_px, sizeof(m.drum_px));
        }
        m.pressed = held;
        fill_stats(&m, &st);
        nav.pages = m.pages;
        if (memcmp(&m, &shown, sizeof(m)) != 0) {
            shown = m;
            ui_render(fb, &m);
            board_lcd_draw(fb);
        }
        handle_keys(now);
        registry_flush();
        s_screen = nav.screen;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void usj_write(const char *data, int len)
{
    while (len > 0) {
        // A block larger than the driver's 256-byte buffer is refused whole.
        int n = usb_serial_jtag_write_bytes(data, len < 128 ? len : 128, pdMS_TO_TICKS(200));
        if (n <= 0) {
            return;
        }
        data += n;
        len -= n;
    }
}

static void run_command(char cmd, const char *arg)
{
    if (cmd == 't') {
        unsigned date, h, mi, sec;
        if (sscanf(arg, "%8u%2u%2u%2u", &date, &h, &mi, &sec) == 4 && h < 24 && mi < 60 && sec < 60) {
            s_set_time = (time_request_t){.date = date, .h = h, .mi = mi, .s = sec, .pending = true};
        }
    } else {
        unsigned x, y;
        if (sscanf(arg, "%3u%3u", &x, &y) == 2) {
            s_test_y = y;
            s_test_x = x;
        }
    }
}

// The USB port can be a console for a PC or a host for the hub, not both. If a
// PC is on the other end, stay a console: esptool then works without pressing
// BOOT, the log of the last session can be read ("l"), the clock can be set
// ("tYYYYMMDDhhmmss") and a tap made ("kXXXYYY", for tests).
static void service_mode_while_pc(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    vTaskDelay(pdMS_TO_TICKS(1500));  // time for a PC to start sending SOF
    char arg[16];
    int need = 0, have = 0;
    char cmd = 0;
    int absent = usb_serial_jtag_is_connected() ? 0 : 10;
    if (!absent) {
        s_notice = "Режим USB";
        s_notice2 = "подключено к компьютеру";
    }
    while (absent < 10) {
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(200)) == 1) {
            if (have < need) {
                arg[have++] = c;
                if (have == need) {
                    arg[have] = 0;
                    run_command(cmd, arg);
                    need = have = 0;
                }
            } else if (c == 't' || c == 'k') {
                cmd = c;
                need = c == 't' ? 14 : 6;
            } else if (c == 'l') {
                logstore_dump(usj_write);
                usj_write("\n--- end of log ---\n", 20);
            } else if (c == 's') {
                char line[160];
                static stats_t st;
                unsigned touch, packets;
                touch_debug(&touch, &packets);
                registry_get_stats(&st);
                const stats_day_t d = stats_get(&st, clock_date());
                int n = snprintf(line, sizeof(line), "image=%s done=%d date=%u today=%d errors=%d tempo=%d touch=%04x/%u screen=%d\n",
                                 flasher_image_name(), registry_total(), (unsigned)clock_date(), d.boards, d.errors,
                                 stats_tempo_s(&d), touch, packets, (int)s_screen);
                usj_write(line, n);
            }
        }
        absent = usb_serial_jtag_is_connected() ? 0 : absent + 1;
    }
    usb_serial_jtag_driver_uninstall();
}

void app_main(void)
{
    board_power_hold();
    esp_err_t lcd = board_lcd_init();
    ESP_LOGI(TAG, "display: %s", esp_err_to_name(lcd));
    esp_err_t reg = registry_init();
    ESP_LOGI(TAG, "registry: %s, %d boards done", esp_err_to_name(reg), registry_total());
    esp_err_t img = flasher_load_image();
    ESP_LOGI(TAG, "image: %s, %s", esp_err_to_name(img), flasher_image_name());
    // The touch controller refuses requests while it is busy; not worth logging.
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    ESP_LOGI(TAG, "touch: %s", esp_err_to_name(touch_init()));
    ESP_LOGI(TAG, "clock: %s, date %u", esp_err_to_name(clock_init()), (unsigned)clock_date());
    xTaskCreatePinnedToCore(ui_task, "ui", 6144, NULL, 2, NULL, 1);

    service_mode_while_pc();

    if (img != ESP_OK || reg != ESP_OK) {
        s_notice = "Ошибка";
        s_notice2 = img != ESP_OK ? "образ Pico повреждён" : "память счётчика";
        return;
    }
    logstore_start();
    ESP_LOGI(TAG, "host mode, image %s, %d boards done", flasher_image_name(), registry_total());
    flasher_start();
    s_ask_date = true;
    s_notice = NULL;
    s_notice2 = NULL;
}
