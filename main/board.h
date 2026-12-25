// Waveshare ESP32-S3-Touch-LCD-1.46: power latch, keys, panel.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

void board_power_hold(void);  // first thing after boot, or the battery cuts off
void board_power_off(void);   // no effect while USB power is present
bool board_key_pwr(void);
bool board_key_boot(void);
esp_err_t board_lcd_init(void);  // also brings up the I2C bus
esp_err_t board_i2c_add(uint8_t addr, i2c_master_dev_handle_t *dev);
void board_lcd_draw(const uint16_t *fb);
