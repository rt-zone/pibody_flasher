// Touch part of the SPD2010. The protocol follows Espressif's
// esp_lcd_touch_spd2010 component (Apache-2.0).
#include "touch.h"

#include "board.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define ADDR 0x53
#define MAX_PACKET (4 + 10 * 6)
#define LOST_MS 250  // no report for this long: the finger is gone

static i2c_master_dev_handle_t s_dev;
static QueueHandle_t s_events;
static volatile bool s_down;
static volatile int s_y;
static volatile unsigned s_status = 0xFFFF, s_packets;

static esp_err_t command(uint8_t reg, uint8_t value)
{
    const uint8_t buf[4] = {reg, 0x00, value, 0x00};
    esp_err_t err = i2c_master_transmit(s_dev, buf, sizeof(buf), 20);
    esp_rom_delay_us(200);
    return err;
}

static esp_err_t read_reg(uint8_t r0, uint8_t r1, uint8_t *dst, size_t len)
{
    const uint8_t reg[2] = {r0, r1};
    esp_err_t err = i2c_master_transmit(s_dev, reg, sizeof(reg), 20);
    if (err == ESP_OK) {
        esp_rom_delay_us(200);
        err = i2c_master_receive(s_dev, dst, len, 20);
        esp_rom_delay_us(200);
    }
    return err;
}

static esp_err_t clear_int(void) { return command(0x02, 1); }

// True while a finger is down.
static bool poll(int *x, int *y)
{
    static bool down;
    static int last_x, last_y;
    static int64_t last_ms;
    const int64_t now = esp_timer_get_time() / 1000;
    uint8_t st[4];

    if (s_dev && read_reg(0x20, 0x00, st, sizeof(st)) == ESP_OK) {
        const size_t len = st[2] | st[3] << 8;
        s_status = st[1] << 8 | st[0];
        if (st[1] & 0x40) {  // in its boot ROM: start the firmware
            clear_int();
            command(0x04, 1);
        } else if (st[1] & 0x20) {  // firmware idle: point mode, start
            command(0x50, 0);
            command(0x46, 0);
            clear_int();
        } else if ((st[1] & 0x08) && len == 0) {
            clear_int();
        } else if ((st[0] & 0x03) && len >= 5 && len <= MAX_PACKET) {
            uint8_t p[MAX_PACKET];
            if (read_reg(0x00, 0x03, p, len) == ESP_OK && (st[0] & 0x01) && p[4] <= 0x0A && len >= 10) {
                down = p[8] != 0;  // weight 0: lifted
                if (down) {
                    last_x = (p[7] & 0xF0) << 4 | p[5];
                    last_y = (p[7] & 0x0F) << 8 | p[6];
                }
                last_ms = now;
                s_packets++;
            }
            // Packets may come in parts; status 0x82 means all has been read.
            uint8_t hdp[8];
            for (int i = 0; i < 4 && read_reg(0xFC, 0x02, hdp, sizeof(hdp)) == ESP_OK; i++) {
                const size_t rest = hdp[2] | hdp[3] << 8;
                if (hdp[5] == 0x82) {
                    clear_int();
                    break;
                }
                if (hdp[5] != 0x00 || rest == 0 || rest > MAX_PACKET || read_reg(0x00, 0x03, p, rest) != ESP_OK) {
                    break;
                }
            }
        } else if ((st[1] & 0x08) && (st[0] & 0x08)) {
            clear_int();
        }
    }
    if (down && now - last_ms > LOST_MS) {
        down = false;
    }
    *x = last_x;
    *y = last_y;
    return down;
}

static void touch_task(void *arg)
{
    bool was_down = false;
    for (;;) {
        touch_event_t e;
        e.down = poll(&e.x, &e.y);
        s_y = e.y;
        s_down = e.down;
        if (e.down != was_down) {
            was_down = e.down;
            xQueueSend(s_events, &e, 0);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t touch_init(void)
{
    esp_err_t err = board_i2c_add(ADDR, &s_dev);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t st[4];
    err = read_reg(0x20, 0x00, st, sizeof(st));
    s_events = xQueueCreate(16, sizeof(touch_event_t));
    if (!s_events || xTaskCreatePinnedToCore(touch_task, "touch", 3072, NULL, 4, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return err;
}

bool touch_now(int *y)
{
    *y = s_y;
    return s_down;
}

bool touch_next(touch_event_t *e) { return s_events && xQueueReceive(s_events, e, 0) == pdTRUE; }

void touch_debug(unsigned *status, unsigned *packets)
{
    *status = s_status;
    *packets = s_packets;
}
