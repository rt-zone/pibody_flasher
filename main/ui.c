#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BG RGB(12, 16, 24)
#define C_PANEL RGB(38, 46, 62)
#define C_TEXT RGB(240, 244, 250)
#define C_DIM RGB(140, 150, 168)
#define C_BLUE RGB(40, 110, 230)
#define C_GREEN RGB(20, 150, 70)
#define C_RED RGB(205, 40, 40)

static uint16_t swap16(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }

static void rect(uint16_t *fb, int x, int y, int w, int h, uint16_t color)
{
    const uint16_t c = swap16(color);
    for (int j = y < 0 ? 0 : y; j < y + h && j < UI_H; j++) {
        for (int i = x < 0 ? 0 : x; i < x + w && i < UI_W; i++) {
            fb[j * UI_W + i] = c;
        }
    }
}

static uint32_t next_cp(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t cp = *p++;
    int extra = cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
    cp &= extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
    while (extra-- && *p) {
        cp = cp << 6 | (*p++ & 0x3F);
    }
    *s = (const char *)p;
    return cp;
}

static const glyph_t *find(const font_t *f, uint32_t cp)
{
    for (int i = 0; i < f->count; i++) {
        if (f->glyphs[i].cp == cp) {
            return &f->glyphs[i];
        }
    }
    return NULL;
}

static int text_width(const font_t *f, const char *s)
{
    int w = 0;
    while (*s) {
        const glyph_t *g = find(f, next_cp(&s));
        w += g ? g->adv : 0;
    }
    return w;
}

static uint16_t blend(uint16_t bg, uint16_t fg, int a)
{
    int r = ((bg >> 11) * (255 - a) + (fg >> 11) * a) / 255;
    int g = (((bg >> 5) & 63) * (255 - a) + ((fg >> 5) & 63) * a) / 255;
    int b = ((bg & 31) * (255 - a) + (fg & 31) * a) / 255;
    return (uint16_t)(r << 11 | g << 5 | b);
}

static void text(uint16_t *fb, const font_t *f, int x, int y, uint16_t color, const char *s)
{
    while (*s) {
        const glyph_t *g = find(f, next_cp(&s));
        if (!g) {
            continue;
        }
        for (int j = 0; j < g->h; j++) {
            for (int i = 0; i < g->w; i++) {
                int px = x + g->x + i, py = y + g->y + j;
                int a = f->data[g->off + j * g->w + i];
                if (a && px >= 0 && px < UI_W && py >= 0 && py < UI_H) {
                    uint16_t *p = &fb[py * UI_W + px];
                    *p = swap16(blend(swap16(*p), color, a));
                }
            }
        }
        x += g->adv;
    }
}

static void centered(uint16_t *fb, const font_t *f, int y, uint16_t color, const char *s)
{
    text(fb, f, (UI_W - text_width(f, s)) / 2, y, color, s);
}

static void draw_slot(uint16_t *fb, int y, const ui_slot_t *s)
{
    const int x = 46, w = UI_W - 2 * x, h = 40;
    char buf[64];
    uint16_t bg = C_PANEL;
    int fill = 0;

    switch (s->state) {
    case SLOT_WAIT:
        snprintf(buf, sizeof(buf), "%d: в очереди", s->port);
        break;
    case SLOT_ERASE:
        snprintf(buf, sizeof(buf), "%d: стирание", s->port);
        break;
    case SLOT_FLASH:
        fill = s->percent;
        snprintf(buf, sizeof(buf), "%d: прошивка %d%%", s->port, s->percent);
        break;
    case SLOT_REBOOT:
        fill = 100;
        snprintf(buf, sizeof(buf), "%d: перезагрузка", s->port);
        break;
    case SLOT_CHECK_WAIT:
    case SLOT_CHECK:
        fill = 100;
        snprintf(buf, sizeof(buf), "%d: проверка", s->port);
        break;
    case SLOT_OK:
        bg = C_GREEN;
        snprintf(buf, sizeof(buf), s->repeat ? "%d: OK, уже №%d" : "%d: OK, №%d", s->port, s->number);
        break;
    case SLOT_ERR:
        bg = C_RED;
        snprintf(buf, sizeof(buf), "%d: %s", s->port, s->err ? s->err : "ошибка");
        break;
    default:
        return;
    }
    rect(fb, x, y, w, h, bg);
    rect(fb, x, y, w * fill / 100, h, C_BLUE);
    const font_t *f = text_width(&font_mid, buf) <= w - 16 ? &font_mid : &font_small;
    text(fb, f, x + 10, y + (h - f->height) / 2, C_TEXT, buf);
}

void ui_render(uint16_t *fb, const ui_model_t *m)
{
    char buf[64];
    rect(fb, 0, 0, UI_W, UI_H, C_BG);

    centered(fb, &font_small, 20, C_DIM, m->image_name ? m->image_name : "");
    snprintf(buf, sizeof(buf), "%d", m->total);
    centered(fb, &font_big, 38, C_TEXT, buf);

    int used = 0;
    for (int i = 0; i < UI_ROWS; i++) {
        used += m->slots[i].state != SLOT_FREE;
    }
    if (m->notice) {
        centered(fb, &font_mid, 180, C_TEXT, m->notice);
        centered(fb, &font_small, 225, C_DIM, m->notice2 ? m->notice2 : "");
    } else if (!used) {
        centered(fb, &font_mid, 190, C_TEXT, "Вставьте Pico W");
        centered(fb, &font_small, 235, C_DIM, m->link);
    } else {
        int y = 146;
        for (int i = 0; i < UI_ROWS; i++) {
            if (m->slots[i].state != SLOT_FREE) {
                draw_slot(fb, y, &m->slots[i]);
                y += 46;
            }
        }
    }
    if (m->last_seconds) {
        snprintf(buf, sizeof(buf), "%d с на плату", m->last_seconds);
        centered(fb, &font_small, 336, C_DIM, buf);
    }
    if (m->errors) {
        snprintf(buf, sizeof(buf), "ошибок: %d", m->errors);
        centered(fb, &font_small, 362, C_RED, buf);
    }
}
