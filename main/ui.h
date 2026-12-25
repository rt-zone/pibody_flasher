// Screen drawing. No ESP-IDF dependency, so it can be rendered on a PC.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_W 412
#define UI_H 412
#define UI_ROWS 4

typedef enum {
    SLOT_FREE = 0,
    SLOT_WAIT,        // in BOOTSEL, queued
    SLOT_ERASE,       // erasing on its own, no USB traffic
    SLOT_FLASH,       // being written
    SLOT_REBOOT,      // waiting for MicroPython to enumerate
    SLOT_CHECK_WAIT,  // MicroPython is up, queued for the check
    SLOT_CHECK,
    SLOT_OK,
    SLOT_ERR,
} slot_state_t;

typedef struct {
    slot_state_t state;
    int port;
    int percent;
    int number;        // registry number, SLOT_OK only
    bool repeat;       // was already in the registry
    const char *err;   // SLOT_ERR only, static string
} ui_slot_t;

typedef struct {
    const char *image_name;
    const char *notice;    // replaces the slot list (service mode, fatal error)
    const char *notice2;
    char link[64];         // USB link state, shown while there are no boards
    int total;
    int errors;
    int last_seconds;      // time of the last good board, 0 if none
    ui_slot_t slots[UI_ROWS];
} ui_model_t;

// fb: UI_W * UI_H pixels, RGB565 big-endian (the panel's byte order).
void ui_render(uint16_t *fb, const ui_model_t *m);
