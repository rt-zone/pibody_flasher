// Boards per day and working speed. Plain C apart from stats_nvs.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define STATS_DAYS 60
// A longer pause between two boards is a break, not work.
#define STATS_MAX_GAP_MS 60000

typedef struct {
    uint32_t date;      // yyyymmdd, 0: the date was not known yet
    uint16_t boards;
    uint16_t errors;
    uint32_t flash_s;   // sum over boards, plugged in to checked
    uint32_t gap_ms;    // sum of the times between boards, breaks left out
    uint32_t gaps;
} stats_day_t;

typedef struct {
    uint32_t count;
    stats_day_t days[STATS_DAYS];  // newest first, an undated one before all
} stats_t;

void stats_board(stats_t *s, uint32_t date, int flash_s, int64_t now_ms);
void stats_error(stats_t *s, uint32_t date);
// The date became known: moves what was counted without one.
void stats_set_date(stats_t *s, uint32_t date);
stats_day_t stats_get(const stats_t *s, uint32_t date);
int stats_total(const stats_t *s);
int stats_tempo_s(const stats_day_t *d);  // seconds per board while working, 0 unknown

uint32_t date_add(uint32_t date, int days);
bool date_valid(uint32_t date);
