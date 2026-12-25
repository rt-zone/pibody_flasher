// Today's date from the board's PCF85063. The chip loses it at power off
// unless a backup battery is fitted; then the date has to be set again.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t clock_init(void);
void clock_poll(void);      // UI task only: reads the chip
uint32_t clock_date(void);  // yyyymmdd, 0 if not known; any task
esp_err_t clock_set(uint32_t date, int hour, int minute, int second);
