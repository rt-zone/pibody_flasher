#include "clock.h"

#include "board.h"
#include "driver/i2c_master.h"
#include "stats.h"

#define ADDR 0x51
#define REG_CTRL1 0x00
#define REG_SECONDS 0x04
#define CTRL1_CAP_12PF5 0x01

static i2c_master_dev_handle_t s_dev;
static volatile uint32_t s_date;

static uint8_t bcd(int v) { return v / 10 << 4 | v % 10; }
static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }

esp_err_t clock_init(void)
{
    esp_err_t err = board_i2c_add(ADDR, &s_dev);
    if (err == ESP_OK) {
        const uint8_t run[] = {REG_CTRL1, CTRL1_CAP_12PF5};
        err = i2c_master_transmit(s_dev, run, sizeof(run), 20);
    }
    clock_poll();
    return err;
}

void clock_poll(void)
{
    const uint8_t reg = REG_SECONDS;
    uint8_t r[7];
    if (!s_dev || i2c_master_transmit_receive(s_dev, &reg, 1, r, sizeof(r), 20) != ESP_OK) {
        return;
    }
    // Bit 7 of the seconds: the oscillator has stopped, the time is garbage.
    const uint32_t date = (2000 + unbcd(r[6])) * 10000 + unbcd(r[5] & 0x1F) * 100 + unbcd(r[3] & 0x3F);
    s_date = !(r[0] & 0x80) && date_valid(date) ? date : 0;
}

uint32_t clock_date(void) { return s_date; }

esp_err_t clock_set(uint32_t date, int hour, int minute, int second)
{
    if (!s_dev || !date_valid(date)) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t w[] = {REG_SECONDS, bcd(second), bcd(minute), bcd(hour), bcd(date % 100), 0,
                         bcd(date / 100 % 100), bcd(date / 10000 % 100)};
    esp_err_t err = i2c_master_transmit(s_dev, w, sizeof(w), 20);
    clock_poll();
    return err;
}
