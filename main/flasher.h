#pragma once
#include "esp_err.h"
#include "ui.h"

// Maps the Pico image partition and checks its SHA-256.
esp_err_t flasher_load_image(void);
const char *flasher_image_name(void);

// Takes over the USB port as a host and starts working.
void flasher_start(void);

// Forgets the errors and the board time shown on the main screen.
void flasher_clear_session(void);

// Fills the part of the model that belongs to the main screen, except notices.
void flasher_get_model(ui_model_t *m);
