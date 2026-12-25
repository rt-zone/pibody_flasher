// Screen drawing. No ESP-IDF dependency, so it can be rendered on a PC.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "stats.h"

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

typedef enum { SCREEN_HOME = 0, SCREEN_MENU, SCREEN_TODAY, SCREEN_DAYS, SCREEN_RESET, SCREEN_DATE } ui_screen_t;

typedef enum {
    BTN_NONE = 0,
    BTN_MENU,
    BTN_STATS,
    BTN_RESET,
    BTN_DATE,
    BTN_BACK,
    BTN_DAYS,
    BTN_MORE,
    BTN_CONFIRM,
    BTN_DAY_MINUS,
    BTN_DAY_PLUS,
    BTN_DATE_OK,
} ui_button_t;

#define UI_DAYS_PER_PAGE 5

typedef struct {
    ui_screen_t screen;
    ui_button_t pressed;
    int page;              // SCREEN_DAYS
    uint32_t date;         // SCREEN_DATE: being edited; SCREEN_TODAY: today
    stats_day_t today;
    int stats_total;
    int pages;
    stats_day_t days[UI_DAYS_PER_PAGE];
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

// Which button of the shown screen is at this point.
ui_button_t ui_hit(ui_screen_t screen, int x, int y);

// What the screen does on a tap. The caller handles the two results that
// reach outside: BTN_CONFIRM (clear the count) and BTN_DATE_OK (m->date set).
ui_button_t ui_tap(ui_model_t *nav, ui_button_t button, uint32_t today);
