#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    bool down;  // false: the finger was lifted
    int x, y;
} touch_event_t;

// Starts a task that polls the panel, so that a short tap is not missed while
// the screen is being drawn.
esp_err_t touch_init(void);
bool touch_next(touch_event_t *e);  // false: nothing new
bool touch_now(int *y);              // is a finger down, and at which height

// Last status word of the controller and the number of touch packets, for the
// service console. Status 0x08xx: its firmware runs.
void touch_debug(unsigned *status, unsigned *packets);
