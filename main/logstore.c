#include "logstore.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

static const esp_partition_t *s_part;
static RingbufHandle_t s_rb;
static vprintf_like_t s_uart;

static const esp_partition_t *part(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x41, "log");
}

static int log_hook(const char *fmt, va_list args)
{
    char line[200];
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (n > 0) {
        if (n >= (int)sizeof(line)) {
            n = sizeof(line) - 1;
        }
        xRingbufferSend(s_rb, line, n, 0);  // dropped if full
    }
    return s_uart(fmt, args);
}

static void log_task(void *arg)
{
    size_t off = 0;
    for (;;) {
        size_t n;
        char *p = xRingbufferReceiveUpTo(s_rb, &n, portMAX_DELAY, 512);
        if (!p) {
            continue;
        }
        if (off + n <= s_part->size) {
            esp_partition_write(s_part, off, p, n);
            off += n;
        }
        vRingbufferReturnItem(s_rb, p);
    }
}

void logstore_start(void)
{
    s_part = part();
    if (!s_part || esp_partition_erase_range(s_part, 0, s_part->size) != ESP_OK) {
        return;
    }
    s_rb = xRingbufferCreate(16384, RINGBUF_TYPE_BYTEBUF);
    if (!s_rb) {
        return;
    }
    s_uart = esp_log_set_vprintf(log_hook);
    xTaskCreate(log_task, "log", 3072, NULL, 1, NULL);
}

void logstore_dump(void (*write)(const char *data, int len))
{
    const esp_partition_t *p = part();
    static char buf[512];
    for (size_t off = 0; p && off < p->size; off += sizeof(buf)) {
        if (esp_partition_read(p, off, buf, sizeof(buf)) != ESP_OK) {
            return;
        }
        const char *end = memchr(buf, 0xFF, sizeof(buf));
        write(buf, end ? end - buf : (int)sizeof(buf));
        if (end) {
            return;
        }
    }
}
