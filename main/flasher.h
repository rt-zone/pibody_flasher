#pragma once
#include "esp_err.h"
#include "ui.h"

// Maps the Pico image partition and checks its SHA-256.
esp_err_t flasher_load_image(void);
const char *flasher_image_name(void);

// Takes over the USB port as a host and starts working.
void flasher_start(void);

// Fills everything except the notices.
void flasher_get_model(ui_model_t *m);
