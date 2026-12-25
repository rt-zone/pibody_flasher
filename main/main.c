// Stand-alone Pico W flasher. See ../README.md.
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "flasher.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "logstore.h"
#include "registry.h"
#include "ui.h"

static const char *TAG = "main";

static const char *volatile s_notice = "Запуск";
static const char *volatile s_notice2 = "";

static void ui_task(void *arg)
{
    uint16_t *fb = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_SPIRAM);
    assert(fb);
    static ui_model_t shown, m;
    memset(&shown, 0xFF, sizeof(shown));
    int pwr = 0, boot = 0;
    bool pwr_seen_up = false;  // the press that switched the board on does not count
    for (;;) {
        memset(&m, 0, sizeof(m));  // padding too: compared with memcmp
        flasher_get_model(&m);
        m.notice = s_notice;
        m.notice2 = s_notice2;
        if (memcmp(&m, &shown, sizeof(m)) != 0) {
            shown = m;
            ui_render(fb, &m);
            board_lcd_draw(fb);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        const bool down = board_key_pwr();
        if (!down && pwr > 0 && pwr < 20 && pwr_seen_up) {
            ESP_LOGI(TAG, "restart by the PWR key");
            vTaskDelay(pdMS_TO_TICKS(300));  // let the log reach the flash
            esp_restart();
        }
        pwr_seen_up |= !down;
        pwr = down ? pwr + 1 : 0;
        if (pwr == 20) {
            ESP_LOGI(TAG, "power off");
            board_power_off();
        }
        boot = board_key_boot() ? boot + 1 : 0;
        if (boot == 70) {
            ESP_LOGW(TAG, "count cleared by the BOOT key, was %d", registry_total());
            registry_clear();
        }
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

// The USB port can be a console for a PC or a host for the hub, not both. If a
// PC is on the other end, stay a console: esptool then works without pressing
// BOOT, and the log of the last session can be read ("l").
static void service_mode_while_pc(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    vTaskDelay(pdMS_TO_TICKS(1500));  // time for a PC to start sending SOF
    int absent = usb_serial_jtag_is_connected() ? 0 : 10;
    if (!absent) {
        s_notice = "Режим USB";
        s_notice2 = "подключено к компьютеру";
    }
    while (absent < 10) {
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(200)) == 1) {
            if (c == 'l') {
                logstore_dump(usj_write);
                usj_write("\n--- end of log ---\n", 20);
            } else if (c == 's') {
                char line[128];
                int n = snprintf(line, sizeof(line), "image=%s done=%d\n", flasher_image_name(), registry_total());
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
    s_notice = NULL;
    s_notice2 = NULL;
}
