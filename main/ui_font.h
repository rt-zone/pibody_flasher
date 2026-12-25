#pragma once
#include <stdint.h>

typedef struct {
    uint32_t cp;
    uint32_t off;
    uint8_t w, h;
    int8_t x, y;
    uint8_t adv;
} glyph_t;

typedef struct {
    const uint8_t *data;
    const glyph_t *glyphs;
    int count;
    int height;
} font_t;
