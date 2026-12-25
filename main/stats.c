#include "stats.h"

#include <string.h>

static int64_t s_last_board_ms = -STATS_MAX_GAP_MS - 1;

// Days since 1970-01-01 and back (Howard Hinnant's civil calendar algorithms).
static int to_days(uint32_t date)
{
    int y = date / 10000, m = date / 100 % 100, d = date % 100;
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static uint32_t from_days(int z)
{
    z += 719468;
    const int era = z / 146097, doe = z - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    return (yoe + era * 400 + (m <= 2)) * 10000 + m * 100 + d;
}

uint32_t date_add(uint32_t date, int days) { return from_days(to_days(date) + days); }

bool date_valid(uint32_t date)
{
    return date >= 20260101 && date <= 20991231 && date % 100 && date / 100 % 100 >= 1 &&
           date / 100 % 100 <= 12 && date_add(date, 0) == date;
}

static bool newer(uint32_t a, uint32_t b) { return b && (!a || a > b); }

static stats_day_t *day(stats_t *s, uint32_t date)
{
    uint32_t i = 0;
    while (i < s->count && newer(s->days[i].date, date)) {
        i++;
    }
    if (i < s->count && s->days[i].date == date) {
        return &s->days[i];
    }
    if (i == STATS_DAYS) {
        i--;  // older than everything kept: replaces the oldest day
    }
    if (s->count == STATS_DAYS) {
        s->count--;
    }
    memmove(&s->days[i + 1], &s->days[i], (s->count - i) * sizeof(s->days[0]));
    s->count++;
    s->days[i] = (stats_day_t){.date = date};
    return &s->days[i];
}

void stats_board(stats_t *s, uint32_t date, int flash_s, int64_t now_ms)
{
    stats_day_t *d = day(s, date);
    d->boards++;
    d->flash_s += flash_s;
    const int64_t gap = now_ms - s_last_board_ms;
    if (gap <= STATS_MAX_GAP_MS) {
        d->gap_ms += gap;
        d->gaps++;
    }
    s_last_board_ms = now_ms;
}

void stats_error(stats_t *s, uint32_t date) { day(s, date)->errors++; }

void stats_set_date(stats_t *s, uint32_t date)
{
    if (!s->count || s->days[0].date != 0) {
        return;
    }
    const stats_day_t u = s->days[0];
    s->count--;
    memmove(&s->days[0], &s->days[1], s->count * sizeof(s->days[0]));
    stats_day_t *d = day(s, date);
    d->boards += u.boards;
    d->errors += u.errors;
    d->flash_s += u.flash_s;
    d->gap_ms += u.gap_ms;
    d->gaps += u.gaps;
}

stats_day_t stats_get(const stats_t *s, uint32_t date)
{
    for (uint32_t i = 0; i < s->count; i++) {
        if (s->days[i].date == date) {
            return s->days[i];
        }
    }
    return (stats_day_t){.date = date};
}

int stats_total(const stats_t *s)
{
    int n = 0;
    for (uint32_t i = 0; i < s->count; i++) {
        n += s->days[i].boards;
    }
    return n;
}

int stats_tempo_s(const stats_day_t *d) { return d->gaps ? (d->gap_ms / d->gaps + 500) / 1000 : 0; }
