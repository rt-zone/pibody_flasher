// Boards already done, keyed by RP2040 flash unique id. Kept in NVS.
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "stats.h"

esp_err_t registry_init(void);
int registry_total(void);
// Returns the board's number, adding it if new; -1 if it could not be saved.
int registry_add(const char *uid, bool *repeat);
void registry_clear(void);  // the count and the ids, not the statistics

// Statistics per day. Counted in RAM by any task, written by registry_flush().
void registry_count_board(uint32_t date, int flash_s);
void registry_count_error(uint32_t date);
void registry_set_date(uint32_t date);
void registry_get_stats(stats_t *out);
void registry_flush(void);
