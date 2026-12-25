// Boards already done, keyed by RP2040 flash unique id. Kept in NVS.
#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t registry_init(void);
int registry_total(void);
// Returns the board's number, adding it if new; -1 if it could not be saved.
int registry_add(const char *uid, bool *repeat);
void registry_clear(void);
