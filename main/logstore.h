// While the USB port is a host there is no console, so the log goes to a flash
// partition and can be read later in service mode.
#pragma once

void logstore_start(void);  // erases the previous session
void logstore_dump(void (*write)(const char *data, int len));
