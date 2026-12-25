#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t touch_init(void);
// Polls the panel; call every 20-50 ms. True while a finger is down.
bool touch_read(int *x, int *y);

// Last status word of the controller and the number of touch packets, for the
// service console. Status 0x08xx: its firmware runs.
void touch_debug(unsigned *status, unsigned *packets);
