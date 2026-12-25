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

// ---------------------------------------------------------------- buttons

typedef struct {
    ui_screen_t screen;
    ui_button_t id;
    int16_t x, y, w, h;
    uint16_t color;
    const char *label;
} button_t;

static const button_t k_buttons[] = {
    {SCREEN_HOME, BTN_MENU, 131, 354, 150, 42, C_PANEL, "Меню"},
    {SCREEN_MENU, BTN_STATS, 61, 84, 290, 56, C_PANEL, "Статистика"},
    {SCREEN_MENU, BTN_RESET, 61, 148, 290, 56, C_PANEL, "Сброс счётчика"},
    {SCREEN_MENU, BTN_DATE, 61, 212, 290, 56, C_PANEL, "Дата"},
    {SCREEN_MENU, BTN_BACK, 61, 276, 290, 56, C_BLUE, "Назад"},
    {SCREEN_TODAY, BTN_DAYS, 72, 306, 130, 52, C_PANEL, "По дням"},
    {SCREEN_TODAY, BTN_BACK, 210, 306, 130, 52, C_BLUE, "Назад"},
    {SCREEN_DAYS, BTN_MORE, 72, 306, 130, 52, C_PANEL, "Ещё"},
    {SCREEN_DAYS, BTN_BACK, 210, 306, 130, 52, C_BLUE, "Назад"},
    {SCREEN_RESET, BTN_CONFIRM, 61, 212, 290, 56, C_RED, "Сбросить"},
    {SCREEN_RESET, BTN_BACK, 61, 276, 290, 56, C_BLUE, "Отмена"},
    {SCREEN_DATE, BTN_DAY_MINUS, 61, 190, 140, 64, C_PANEL, "- день"},
    {SCREEN_DATE, BTN_DAY_PLUS, 211, 190, 140, 64, C_PANEL, "+ день"},
    {SCREEN_DATE, BTN_DATE_OK, 96, 272, 220, 60, C_GREEN, "Готово"},
};
#define BUTTONS (int)(sizeof(k_buttons) / sizeof(k_buttons[0]))

ui_button_t ui_hit(ui_screen_t screen, int x, int y)
{
    // The main screen has one button; any place on it will do.
    if (screen == SCREEN_HOME) {
        return BTN_MENU;
    }
    // Elsewhere the nearest button wins, as long as the tap is close to it.
    // Clearing the count has to be hit exactly.
    ui_button_t best = BTN_NONE;
    int best_distance = 40;
    for (int i = 0; i < BUTTONS; i++) {
        const button_t *b = &k_buttons[i];
        if (b->screen != screen) {
            continue;
        }
        const int dx = x < b->x ? b->x - x : x >= b->x + b->w ? x - (b->x + b->w - 1) : 0;
        const int dy = y < b->y ? b->y - y : y >= b->y + b->h ? y - (b->y + b->h - 1) : 0;
        const int distance = dx > dy ? dx : dy;
        if (distance < best_distance && (distance == 0 || b->id != BTN_CONFIRM)) {
            best = b->id;
            best_distance = distance;
        }
    }
    return best;
}

ui_button_t ui_tap(ui_model_t *nav, ui_button_t button, uint32_t today)
{
    switch (button) {
    case BTN_MENU:
        nav->screen = SCREEN_MENU;
        break;
    case BTN_STATS:
        nav->screen = SCREEN_TODAY;
        break;
    case BTN_RESET:
        nav->screen = SCREEN_RESET;
        break;
    case BTN_DATE:
        nav->screen = SCREEN_DATE;
        nav->date = today;
        break;
    case BTN_DAYS:
        nav->screen = SCREEN_DAYS;
        nav->page = 0;
        break;
    case BTN_MORE:
        nav->page = nav->pages ? (nav->page + 1) % nav->pages : 0;
        break;
    case BTN_BACK:
        nav->screen = nav->screen == SCREEN_MENU ? SCREEN_HOME : nav->screen == SCREEN_DAYS ? SCREEN_TODAY : SCREEN_MENU;
        break;
    case BTN_DAY_MINUS:
    case BTN_DAY_PLUS: {
        const uint32_t next = date_add(nav->date, button == BTN_DAY_PLUS ? 1 : -1);
        if (date_valid(next)) {
            nav->date = next;
        }
        break;
    }
    case BTN_CONFIRM:
    case BTN_DATE_OK:
        nav->screen = SCREEN_HOME;
        return button;
    default:
        break;
    }
    return BTN_NONE;
}

static void draw_buttons(uint16_t *fb, const ui_model_t *m)
{
    for (int i = 0; i < BUTTONS; i++) {
        const button_t *b = &k_buttons[i];
        if (b->screen != m->screen || (b->id == BTN_MORE && m->pages < 2)) {
            continue;
        }
        const bool down = m->pressed == b->id;
        rect(fb, b->x, b->y, b->w, b->h, down ? C_TEXT : b->color);
        const font_t *f = text_width(&font_mid, b->label) <= b->w - 12 ? &font_mid : &font_small;
        text(fb, f, b->x + (b->w - text_width(f, b->label)) / 2, b->y + (b->h - f->height) / 2,
             down ? C_BG : C_TEXT, b->label);
    }
}

// ---------------------------------------------------------------- screens

static void format_date(char *buf, size_t size, uint32_t date, bool year)
{
    if (!date) {
        snprintf(buf, size, "без даты");
    } else if (year) {
        snprintf(buf, size, "%02d.%02d.%04d", (int)(date % 100), (int)(date / 100 % 100), (int)(date / 10000));
    } else {
        snprintf(buf, size, "%02d.%02d", (int)(date % 100), (int)(date / 100 % 100));
    }
}

static void draw_today(uint16_t *fb, const ui_model_t *m)
{
    char buf[64], date[24];
    const stats_day_t *d = &m->today;
    format_date(date, sizeof(date), d->date, false);
    snprintf(buf, sizeof(buf), "Сегодня, %s", date);
    centered(fb, &font_small, 28, C_DIM, buf);
    snprintf(buf, sizeof(buf), "%d", d->boards);
    centered(fb, &font_big, 48, C_TEXT, buf);

    const int tempo = stats_tempo_s(d);
    if (tempo) {
        snprintf(buf, sizeof(buf), "%d с на плату", tempo);
        centered(fb, &font_mid, 160, C_TEXT, buf);
        snprintf(buf, sizeof(buf), "это %d плат в час", 3600 / tempo);
        centered(fb, &font_small, 200, C_DIM, buf);
    } else {
        centered(fb, &font_small, 170, C_DIM, "темп появится после 2 плат");
    }
    if (d->boards) {
        snprintf(buf, sizeof(buf), "сама прошивка: %d с", (int)(d->flash_s / d->boards));
        centered(fb, &font_small, 230, C_DIM, buf);
    }
    snprintf(buf, sizeof(buf), "ошибок: %d", d->errors);
    centered(fb, &font_small, 260, d->errors ? C_RED : C_DIM, buf);
}

static void draw_days(uint16_t *fb, const ui_model_t *m)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "Всего плат: %d", m->stats_total);
    centered(fb, &font_small, 34, C_DIM, buf);
    if (!m->stats_total && !m->days[0].errors) {
        centered(fb, &font_mid, 160, C_TEXT, "Пока пусто");
        return;
    }
    text(fb, &font_small, 70, 68, C_DIM, "день");
    text(fb, &font_small, 190, 68, C_DIM, "плат");
    text(fb, &font_small, 272, 68, C_DIM, "с/плату");
    for (int i = 0; i < UI_DAYS_PER_PAGE; i++) {
        const stats_day_t *d = &m->days[i];
        if (!d->boards && !d->errors) {
            continue;
        }
        const int y = 98 + i * 40;
        rect(fb, 56, y - 2, UI_W - 112, 36, C_PANEL);
        format_date(buf, sizeof(buf), d->date, false);
        text(fb, d->date ? &font_mid : &font_small, 70, y + (d->date ? 0 : 5), C_TEXT, buf);
        snprintf(buf, sizeof(buf), "%d", d->boards);
        text(fb, &font_mid, 190, y, C_TEXT, buf);
        const int tempo = stats_tempo_s(d);
        snprintf(buf, sizeof(buf), tempo ? "%d" : "-", tempo);
        text(fb, &font_mid, 290, y, C_TEXT, buf);
    }
}

static void draw_home(uint16_t *fb, const ui_model_t *m)
{
    char buf[96];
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
        int y = 142;
        for (int i = 0; i < UI_ROWS; i++) {
            if (m->slots[i].state != SLOT_FREE) {
                draw_slot(fb, y, &m->slots[i]);
                y += 46;
            }
        }
    }
    if (m->errors) {
        snprintf(buf, sizeof(buf), m->last_seconds ? "ошибок: %d, плата: %d с" : "ошибок: %d", m->errors, m->last_seconds);
        centered(fb, &font_small, 327, C_RED, buf);
    } else if (m->last_seconds) {
        snprintf(buf, sizeof(buf), "%d с на плату", m->last_seconds);
        centered(fb, &font_small, 327, C_DIM, buf);
    }
}

void ui_render(uint16_t *fb, const ui_model_t *m)
{
    char buf[64];
    rect(fb, 0, 0, UI_W, UI_H, C_BG);
    switch (m->screen) {
    case SCREEN_HOME:
        draw_home(fb, m);
        break;
    case SCREEN_MENU:
        centered(fb, &font_mid, 36, C_TEXT, "Меню");
        break;
    case SCREEN_TODAY:
        draw_today(fb, m);
        break;
    case SCREEN_DAYS:
        draw_days(fb, m);
        break;
    case SCREEN_RESET:
        centered(fb, &font_mid, 70, C_TEXT, "Сбросить счётчик?");
        snprintf(buf, sizeof(buf), "сейчас: %d", m->total);
        centered(fb, &font_mid, 116, C_TEXT, buf);
        centered(fb, &font_small, 162, C_DIM, "статистика по дням останется");
        break;
    case SCREEN_DATE:
        centered(fb, &font_mid, 66, C_TEXT, "Какой сегодня день?");
        format_date(buf, sizeof(buf), m->date, true);
        centered(fb, &font_mid, 126, C_TEXT, buf);
        break;
    }
    draw_buttons(fb, m);
}
