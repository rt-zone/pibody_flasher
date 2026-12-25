// USB host side: finds Pico boards behind the hub, writes the image over
// PICOBOOT (RP2040 datasheet, 2.8.5), then checks the booted board over the
// MicroPython raw REPL.
//
// client_task owns device open/close and the slot list. A worker owns the
// transfers of the one slot it marked busy.
#include "flasher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clock.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "registry.h"
#include "soc/usb_dwc_struct.h"
#include "usb/usb_host.h"

static const char *TAG = "flasher";

// The ESP32-S3 has 8 host channels: the hub takes 2, a board being flashed 3,
// a waiting board 1. One worker leaves room for 4 boards; two workers would
// limit the hub to 2 boards.
#define WORKERS 1

#define VID_RPI 0x2E8A
#define PID_BOOTSEL 0x0003
#define PID_RP2350_BOOTSEL 0x000F
#define PID_MICROPYTHON 0x0005

#define CHUNK (64 * 1024)
#define SECTOR 4096
#define XFER_BYTES (16 * 1024)
#define MPS 64
#define FLASH_BASE 0x10000000u
#define MAX_CHUNKS 32
#define MAX_SLOTS 8

#define REBOOT_TIMEOUT_MS 20000
#define GONE_ERROR_SHOW_MS 8000
// 1: every step of the USB hub driver goes to the log, which then fills up in
// about 5 minutes. For hub problems only.
#define USB_DEBUG_LOG 0
#define ERASE_TYPICAL_MS 6500  // measured 7.0 s; the rest is waited for on the wire

// ---------------------------------------------------------------- image

typedef struct {
    char magic[4];
    uint32_t size;
    uint32_t files;
    uint8_t sha256[32];
    char name[32];
    char version[96];
} image_header_t;

static const image_header_t *s_hdr;
static const uint8_t *s_img;

esp_err_t flasher_load_image(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "pico_img");
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NOT_FOUND, TAG, "no pico_img partition");
    const void *map;
    esp_partition_mmap_handle_t h;
    ESP_RETURN_ON_ERROR(esp_partition_mmap(p, 0, p->size, ESP_PARTITION_MMAP_DATA, &map, &h), TAG, "mmap");
    const image_header_t *hdr = map;
    ESP_RETURN_ON_FALSE(memcmp(hdr->magic, "PBF1", 4) == 0 && hdr->size % CHUNK == 0 && hdr->size > 0 &&
                            hdr->size <= MAX_CHUNKS * CHUNK && hdr->size + SECTOR <= p->size &&
                            hdr->name[31] == 0 && hdr->version[95] == 0,
                        ESP_ERR_INVALID_STATE, TAG, "bad image header");
    uint8_t sha[32];
    mbedtls_sha256((const uint8_t *)map + SECTOR, hdr->size, sha, 0);
    ESP_RETURN_ON_FALSE(memcmp(sha, hdr->sha256, 32) == 0, ESP_ERR_INVALID_CRC, TAG, "image hash mismatch");
    s_hdr = hdr;
    s_img = (const uint8_t *)map + SECTOR;
    return ESP_OK;
}

const char *flasher_image_name(void) { return s_hdr ? s_hdr->name : "нет образа"; }

// ---------------------------------------------------------------- slots

typedef struct {
    ui_slot_t ui;
    // Position on the bus: survives the reboot from BOOTSEL to MicroPython.
    usb_device_handle_t parent;
    uint8_t port;
    usb_device_handle_t dev;  // NULL while unplugged or rebooting
    bool busy;                // a worker is using dev
    volatile bool gone;              // unplugged, to be closed once not busy
    bool hub_lost;            // gone together with the whole hub
    int64_t deadline;         // REBOOT timeout, or when a deviceless ERR disappears
    int64_t not_before;       // earliest time to start the queued job
    int64_t started;          // when flashing began
    int64_t erase_started;
    bool erase_ack_due;       // the board has not confirmed the erase yet
    int erase_ms;
    int next_chunk;           // where a paused write continues, 0 if not started
} slot_t;

static slot_t s_slots[MAX_SLOTS];
static SemaphoreHandle_t s_lock;
static usb_host_client_handle_t s_client;
static QueueHandle_t s_events;
static int s_errors;
static int s_last_seconds;
static char s_link[64];
static int64_t s_other_until;  // s_link shows a device that is not a Pico

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static void set_error(slot_t *s, const char *msg)
{
    ESP_LOGE(TAG, "port %d: %s", s->port, msg);
    s->ui.state = SLOT_ERR;
    s->ui.err = msg;
    s_errors++;
    registry_count_error(clock_date());
}

void flasher_clear_session(void)
{
    if (!s_lock) {
        return;
    }
    lock();
    s_errors = 0;
    s_last_seconds = 0;
    unlock();
}

static const char *gone_message(const slot_t *s) { return s->hub_lost ? "хаб отключился" : "вынули раньше"; }

void flasher_get_model(ui_model_t *m)
{
    m->image_name = flasher_image_name();
    m->total = registry_total();
    if (!s_lock) {
        return;
    }
    lock();
    m->errors = s_errors;
    m->last_seconds = s_last_seconds;
    strlcpy(m->link, s_link, sizeof(m->link));
    // Rows in port order, so a row does not jump when another board leaves.
    int n = 0;
    for (int port = 0; port < 256 && n < UI_ROWS; port++) {
        for (int i = 0; i < MAX_SLOTS && n < UI_ROWS; i++) {
            const ui_slot_t *u = &s_slots[i].ui;
            if (u->state != SLOT_FREE && s_slots[i].port == port) {
                ui_slot_t *o = &m->slots[n++];
                o->state = u->state;
                o->port = port;
                o->percent = u->percent;
                o->number = u->number;
                o->repeat = u->repeat;
                o->err = u->err;
            }
        }
    }
    unlock();
}

// ---------------------------------------------------------------- transfers

typedef struct {
    usb_transfer_t *out, *in, *ctrl;
    SemaphoreHandle_t out_done, in_done, ctrl_done;
    uint8_t *chunk;  // read-back buffer
    slot_t *slot;
    usb_device_handle_t dev;
    uint8_t itf, ep_out, ep_in;
    bool in_pending;
    uint32_t token;
    int64_t us_read, us_write;  // time spent on the current board
    uint32_t out_packets, in_packets;  // since the endpoints were at DATA0
} worker_t;

static void xfer_cb(usb_transfer_t *t) { xSemaphoreGive((SemaphoreHandle_t)t->context); }

static void cancel(worker_t *w, uint8_t ep, SemaphoreHandle_t done)
{
    usb_host_endpoint_halt(w->dev, ep);
    usb_host_endpoint_flush(w->dev, ep);
    if (xSemaphoreTake(done, pdMS_TO_TICKS(2000)) != pdTRUE) {
        ESP_LOGE(TAG, "transfer did not cancel, ep %02x", ep);
    }
    usb_host_endpoint_clear(w->dev, ep);
}

static esp_err_t bulk(worker_t *w, usb_transfer_t *t, uint8_t ep, int len, int timeout_ms)
{
    SemaphoreHandle_t done = t->context;
    xSemaphoreTake(done, 0);
    t->device_handle = w->dev;
    t->bEndpointAddress = ep;
    t->num_bytes = len;
    t->flags = 0;
    ESP_RETURN_ON_ERROR(usb_host_transfer_submit(t), TAG, "submit ep %02x", ep);
    if (xSemaphoreTake(done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGE(TAG, "timeout, ep %02x len %d", ep, len);
        cancel(w, ep, done);
        return ESP_ERR_TIMEOUT;
    }
    if (t->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGE(TAG, "ep %02x status %d", ep, t->status);
        if (t->status == USB_TRANSFER_STATUS_STALL || t->status == USB_TRANSFER_STATUS_ERROR) {
            usb_host_endpoint_flush(w->dev, ep);
            usb_host_endpoint_clear(w->dev, ep);
        }
        return ESP_FAIL;
    }
    // A transfer that ends early, or an empty one, has one extra short packet.
    if (ep & 0x80) {
        w->in_packets += t->actual_num_bytes / MPS + (t->actual_num_bytes < len);
    } else {
        w->out_packets += len ? (len + MPS - 1) / MPS : 1;
    }
    return ESP_OK;
}

static esp_err_t control(worker_t *w, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len)
{
    usb_setup_packet_t *s = (usb_setup_packet_t *)w->ctrl->data_buffer;
    s->bmRequestType = type;
    s->bRequest = req;
    s->wValue = value;
    s->wIndex = index;
    s->wLength = len;
    xSemaphoreTake(w->ctrl_done, 0);
    w->ctrl->device_handle = w->dev;
    w->ctrl->bEndpointAddress = 0;
    w->ctrl->num_bytes = sizeof(*s) + len;
    ESP_RETURN_ON_ERROR(usb_host_transfer_submit_control(s_client, w->ctrl), TAG, "control submit");
    // EP0 cannot be cancelled by a client; a dead device ends it with NO_DEVICE.
    if (xSemaphoreTake(w->ctrl_done, pdMS_TO_TICKS(30000)) != pdTRUE) {
        ESP_LOGE(TAG, "control transfer hung, restarting");
        esp_restart();
    }
    return w->ctrl->status == USB_TRANSFER_STATUS_COMPLETED ? ESP_OK : ESP_FAIL;
}

// Finds the first interface of the class that has a bulk IN + OUT pair.
static bool find_interface(worker_t *w, uint8_t cls)
{
    const usb_config_desc_t *cfg;
    if (usb_host_get_active_config_descriptor(w->dev, &cfg) != ESP_OK) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)cfg, *end = p + cfg->wTotalLength;
    bool match = false;
    w->ep_in = w->ep_out = 0;
    while (p + 2 <= end && p[0] >= 2 && p + p[0] <= end) {
        if (p[1] == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *d = (const usb_intf_desc_t *)p;
            match = d->bInterfaceClass == cls;
            if (match) {
                w->itf = d->bInterfaceNumber;
                w->ep_in = w->ep_out = 0;
            }
        } else if (p[1] == USB_B_DESCRIPTOR_TYPE_ENDPOINT && match) {
            const usb_ep_desc_t *e = (const usb_ep_desc_t *)p;
            if ((e->bmAttributes & 3) == 2) {
                *(e->bEndpointAddress & 0x80 ? &w->ep_in : &w->ep_out) = e->bEndpointAddress;
            }
            if (w->ep_in && w->ep_out) {
                return true;
            }
        }
        p += p[0];
    }
    return false;
}

// ---------------------------------------------------------------- PICOBOOT

enum {
    PC_EXCLUSIVE = 0x01,
    PC_REBOOT = 0x02,
    PC_FLASH_ERASE = 0x03,
    PC_READ = 0x84,
    PC_WRITE = 0x05,
    PC_EXIT_XIP = 0x06,
    PC_ENTER_CMD_XIP = 0x07,
    PC_EXEC = 0x08,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t token;
    uint8_t cmd;
    uint8_t cmd_size;
    uint16_t reserved;
    uint32_t transfer_len;
    uint32_t args[4];
} pb_cmd_t;
_Static_assert(sizeof(pb_cmd_t) == 32, "PICOBOOT command is 32 bytes");

static esp_err_t pb_send(worker_t *w, uint8_t cmd, uint8_t cmd_size, uint32_t len, uint32_t a0, uint32_t a1, uint32_t a2)
{
    pb_cmd_t c = {
        .magic = 0x431FD10B,
        .token = ++w->token,
        .cmd = cmd,
        .cmd_size = cmd_size,
        .transfer_len = len,
        .args = {a0, a1, a2},
    };
    memcpy(w->out->data_buffer, &c, sizeof(c));
    return bulk(w, w->out, w->ep_out, sizeof(c), 3000);
}

// Commands that end with the device's empty IN packet, sent when it is done.
static esp_err_t pb_ack_in(worker_t *w, int timeout_ms) { return bulk(w, w->in, w->ep_in, MPS, timeout_ms); }

static esp_err_t pb_simple(worker_t *w, uint8_t cmd, uint8_t cmd_size, uint32_t a0, uint32_t a1, uint32_t a2, int timeout_ms)
{
    ESP_RETURN_ON_ERROR(pb_send(w, cmd, cmd_size, 0, a0, a1, a2), TAG, "cmd %02x", cmd);
    return pb_ack_in(w, timeout_ms);
}

static esp_err_t pb_read_mem(worker_t *w, uint32_t addr, uint8_t *dst, uint32_t len)
{
    ESP_RETURN_ON_ERROR(pb_send(w, PC_READ, 8, len, addr, len, 0), TAG, "read");
    while (len) {
        int n = len < XFER_BYTES ? len : XFER_BYTES;
        ESP_RETURN_ON_ERROR(bulk(w, w->in, w->ep_in, n, 3000), TAG, "read data");
        ESP_RETURN_ON_FALSE(w->in->actual_num_bytes == n, ESP_ERR_INVALID_SIZE, TAG, "short read");
        memcpy(dst, w->in->data_buffer, n);
        dst += n;
        len -= n;
    }
    return bulk(w, w->out, w->ep_out, 0, 3000);
}

static esp_err_t pb_read_untimed(worker_t *w, uint32_t off, uint8_t *dst, uint32_t len)
{
    ESP_RETURN_ON_ERROR(pb_simple(w, PC_ENTER_CMD_XIP, 0, 0, 0, 0, 3000), TAG, "xip");
    return pb_read_mem(w, FLASH_BASE + off, dst, len);
}

static esp_err_t pb_erase(worker_t *w, uint32_t off, uint32_t len)
{
    ESP_RETURN_ON_ERROR(pb_simple(w, PC_EXIT_XIP, 0, 0, 0, 0, 3000), TAG, "exit xip");
    return pb_simple(w, PC_FLASH_ERASE, 8, FLASH_BASE + off, len, 0, 15000);
}

static esp_err_t pb_write_mem(worker_t *w, uint32_t addr, const uint8_t *src, uint32_t len)
{
    ESP_RETURN_ON_ERROR(pb_send(w, PC_WRITE, 8, len, addr, len, 0), TAG, "write");
    while (len) {
        int n = len < XFER_BYTES ? len : XFER_BYTES;
        memcpy(w->out->data_buffer, src, n);
        ESP_RETURN_ON_ERROR(bulk(w, w->out, w->ep_out, n, 5000), TAG, "write data");
        src += n;
        len -= n;
    }
    return pb_ack_in(w, 5000);
}

static esp_err_t pb_write_untimed(worker_t *w, uint32_t off, const uint8_t *src, uint32_t len)
{
    ESP_RETURN_ON_ERROR(pb_simple(w, PC_EXIT_XIP, 0, 0, 0, 0, 3000), TAG, "exit xip");
    return pb_write_mem(w, FLASH_BASE + off, src, len);
}

// Releasing and claiming the interface again restarts the host's data toggles
// at DATA0, but the board keeps its own. Both agree only after an even number
// of packets each way, so pad with harmless commands before a release.
static esp_err_t pb_align_toggles(worker_t *w, bool out_odd)
{
    if ((w->out_packets & 1) != out_odd) {  // one packet each way
        ESP_RETURN_ON_ERROR(pb_simple(w, PC_EXIT_XIP, 0, 0, 0, 0, 3000), TAG, "pad");
    }
    if (w->in_packets & 1) {  // two OUT packets, one IN
        ESP_RETURN_ON_ERROR(pb_read_mem(w, 0, w->chunk, MPS), TAG, "pad");
    }
    return ESP_OK;
}

// PC_FLASH_ERASE erases 4 KB sectors, 15 s for the whole flash. The bootrom's
// own flash_range_erase() can use 64 KB blocks (command D8h), so call that
// from a stub in RAM. Returns once the erase is running; the board confirms the
// end with the usual empty IN packet.
static esp_err_t pb_start_erase_all(worker_t *w)
{
    // Bootrom: "Mu" magic at 0x10, 16-bit pointer to the function table at
    // 0x14; entries are {code, address} pairs of 16 bits, ended by code 0.
    ESP_RETURN_ON_ERROR(pb_read_mem(w, 0, w->chunk, 1024), TAG, "rom");
    const uint16_t *rom = (const uint16_t *)w->chunk;
    ESP_RETURN_ON_FALSE(w->chunk[0x10] == 'M' && w->chunk[0x11] == 'u', ESP_ERR_NOT_FOUND, TAG, "rom magic");
    uint32_t fn = 0;
    for (int i = rom[0x14 / 2] / 2; i + 1 < 512 && rom[i]; i += 2) {
        if (rom[i] == ('R' | 'E' << 8)) {
            fn = rom[i + 1];
        }
    }
    ESP_RETURN_ON_FALSE(fn, ESP_ERR_NOT_FOUND, TAG, "no flash_range_erase in rom");

    const struct {
        uint16_t code[6];
        uint32_t offset, count, block_size, block_cmd, fn;
    } stub = {
        .code = {
            0xB510,  // push  {r4, lr}
            0xA402,  // adr   r4, offset
            0xCC0F,  // ldmia r4!, {r0-r3}
            0x6824,  // ldr   r4, [r4]
            0x47A0,  // blx   r4
            0xBD10,  // pop   {r4, pc}
        },
        .offset = 0,
        .count = s_hdr->size,
        .block_size = 64 * 1024,
        .block_cmd = 0xD8,
        .fn = fn | 1,
    };
    const uint32_t ram = 0x20010000;
    ESP_RETURN_ON_ERROR(pb_write_mem(w, ram, (const uint8_t *)&stub, sizeof(stub)), TAG, "stub");
    ESP_RETURN_ON_ERROR(pb_simple(w, PC_EXIT_XIP, 0, 0, 0, 0, 3000), TAG, "exit xip");
    ESP_RETURN_ON_ERROR(pb_align_toggles(w, true), TAG, "align");  // PC_EXEC itself is one more OUT packet
    return pb_send(w, PC_EXEC, 4, 0, ram, 0, 0);
}

static esp_err_t pb_read(worker_t *w, uint32_t off, uint8_t *dst, uint32_t len)
{
    const int64_t t = esp_timer_get_time();
    esp_err_t err = pb_read_untimed(w, off, dst, len);
    w->us_read += esp_timer_get_time() - t;
    return err;
}

static esp_err_t pb_write(worker_t *w, uint32_t off, const uint8_t *src, uint32_t len)
{
    const int64_t t = esp_timer_get_time();
    esp_err_t err = pb_write_untimed(w, off, src, len);
    w->us_write += esp_timer_get_time() - t;
    return err;
}

static bool is_blank(const uint8_t *p, size_t n)
{
    return p[0] == 0xFF && memcmp(p, p + 1, n - 1) == 0;
}

// Writes (or, with verify, reads back and compares) the non-blank sectors of a
// range. *differs is only set, never cleared.
static esp_err_t do_sectors(worker_t *w, uint32_t from, uint32_t to, bool verify, bool *differs)
{
    while (from < to) {
        if (is_blank(s_img + from, SECTOR)) {
            from += SECTOR;
            continue;
        }
        uint32_t end = from + SECTOR;
        while (end < to && !is_blank(s_img + end, SECTOR)) {
            end += SECTOR;
        }
        const uint32_t len = end - from;
        if (verify) {
            ESP_RETURN_ON_ERROR(pb_read(w, from, w->chunk, len), TAG, "verify at %x", (unsigned)from);
            *differs |= memcmp(w->chunk, s_img + from, len) != 0;
        } else {
            ESP_RETURN_ON_ERROR(pb_write(w, from, s_img + from, len), TAG, "write at %x", (unsigned)from);
        }
        from = end;
    }
    return ESP_OK;
}

static void set_percent(worker_t *w, int percent)
{
    lock();
    w->slot->ui.percent = percent;
    unlock();
}

static const char *const LINK = "сбой связи";
static int s_erase_failures;    // two in a row: use the bootrom's slow erase
static int s_overlap_failures;  // two in a row: do not release a board while it erases

// First job for a board. Leaves it erasing, or erased, with toggles aligned.
static const char *erase_board(worker_t *w)
{
    slot_t *s = w->slot;
    w->out_packets = w->in_packets = 0;
    // Interface reset, as picotool does: clears a command left half-way.
    control(w, 0x41, 0x41, 0, w->itf, 0);
    if (pb_simple(w, PC_EXCLUSIVE, 1, 1, 0, 0, 3000) != ESP_OK) {
        return LINK;
    }
    // Sector 0 holds the second stage bootloader. It is erased first and
    // written last, so a board unplugged half-way still starts in BOOTSEL and
    // needs no button press.
    s->erase_started = now_ms();
    if (s_erase_failures < 2) {
        if (pb_start_erase_all(w) != ESP_OK) {
            s_erase_failures++;
            return LINK;
        }
        s->erase_ack_due = true;
        return NULL;
    }
    for (uint32_t off = 0; off < s_hdr->size; off += CHUNK) {
        if (pb_erase(w, off, CHUNK) != ESP_OK) {
            return LINK;
        }
    }
    s->erase_ack_due = false;
    return pb_align_toggles(w, false) == ESP_OK ? NULL : LINK;
}

// Is there a short job (a check, or an erase to start) worth pausing a write for?
static bool short_job_waiting(void)
{
    bool found = false;
    const int64_t now = now_ms();
    lock();
    for (int i = 0; i < MAX_SLOTS; i++) {
        const slot_t *s = &s_slots[i];
        found |= (s->ui.state == SLOT_WAIT || s->ui.state == SLOT_CHECK_WAIT) && s->dev && !s->gone &&
                 now >= s->not_before;
    }
    unlock();
    return found;
}

// Second job: writes an erased board, verifies it and reboots it. May stop
// between chunks with *paused set; calling it again continues.
static const char *write_board(worker_t *w, bool *paused)
{
    slot_t *s = w->slot;
    const int chunks = s_hdr->size / CHUNK;
    // Every way into this function has aligned toggles, see pb_align_toggles().
    w->out_packets = w->in_packets = 0;
    *paused = false;
    if (s->erase_ack_due) {
        if (pb_ack_in(w, 65000) != ESP_OK) {  // flash datasheet maximum: 2 s per block
            s_erase_failures++;
            return LINK;
        }
        s->erase_ack_due = false;
        s_erase_failures = 0;
    }
    if (!s->next_chunk) {
        s->next_chunk = 1;
        s->erase_ms = now_ms() - s->erase_started;
        w->us_read = w->us_write = 0;
    }

    for (int k = s->next_chunk; k <= chunks; k++) {
        const int c = k % chunks;  // 1, 2, ... , 0
        const uint32_t off = c * CHUNK;
        bool good = false;
        for (int attempt = 0; attempt < 3 && !good; attempt++) {
            if (attempt && pb_erase(w, off, CHUNK) != ESP_OK) {
                return LINK;
            }
            bool differs = false;
            if (do_sectors(w, c ? off : SECTOR, off + CHUNK, false, NULL) != ESP_OK ||
                (c == 0 && do_sectors(w, 0, SECTOR, false, NULL) != ESP_OK) ||
                do_sectors(w, off, off + CHUNK, true, &differs) != ESP_OK) {
                return LINK;
            }
            good = !differs;
            if (!good) {
                ESP_LOGW(TAG, "port %d: chunk %d differs, attempt %d", w->slot->port, c, attempt + 1);
            }
        }
        if (!good) {
            if (c == 0) {
                pb_erase(w, 0, CHUNK);  // do not leave a bootable bad image
            }
            return "flash не записалась";
        }
        set_percent(w, 99 * k / chunks);
        s->next_chunk = k + 1;
        if (k < chunks && s_overlap_failures < 2 && short_job_waiting()) {
            *paused = true;
            return pb_align_toggles(w, false) == ESP_OK ? NULL : LINK;
        }
    }
    ESP_LOGI(TAG, "port %d: erase with waiting %d ms, write %d ms, verify %d ms", s->port, s->erase_ms,
             (int)(w->us_write / 1000), (int)(w->us_read / 1000));
    // pc = 0: normal boot from flash.
    if (pb_simple(w, PC_REBOOT, 12, 0, 0x20042000, 100, 3000) != ESP_OK) {
        return LINK;
    }
    return NULL;
}

// ---------------------------------------------------------------- check over raw REPL

// Runs on the board. The LED is left blinking, so that the right board is taken
// out: next to it another one may still be written. The timer comes last, after
// the reply, and keeps running in the raw REPL.
static const char CHECK_SCRIPT[] =
    "import os,machine,network\n"
    "from binascii import hexlify as h\n"
    "w=network.WLAN(network.STA_IF)\n"
    "w.active(True)\n"
    "m=h(w.config('mac')).decode()\n"
    "def c(p):\n"
    " n=0\n"
    " for e in os.ilistdir(p or '/'):\n"
    "  n+=c(p+'/'+e[0]) if e[1]==0x4000 else 1\n"
    " return n\n"
    "l=machine.Pin('LED',machine.Pin.OUT)\n"
    "l.on()\n"
    "print('PB|%s|%s|%d|%s|'%(h(machine.unique_id()).decode(),m,c(''),os.uname().version))\n"
    "t=machine.Timer(period=150,callback=lambda _:l.toggle())\n";

static esp_err_t cdc_write(worker_t *w, const char *s, int len)
{
    while (len > 0) {
        int n = len < MPS - 1 ? len : MPS - 1;  // always a short packet
        memcpy(w->out->data_buffer, s, n);
        ESP_RETURN_ON_ERROR(bulk(w, w->out, w->ep_out, n, 3000), TAG, "cdc write");
        s += n;
        len -= n;
    }
    return ESP_OK;
}

// One packet at a time; the request stays queued across calls, since
// cancelling it could lose data. Returns bytes, 0 on timeout, -1 on error.
static int cdc_read(worker_t *w, char *dst, int timeout_ms)
{
    if (!w->in_pending) {
        xSemaphoreTake(w->in_done, 0);
        w->in->device_handle = w->dev;
        w->in->bEndpointAddress = w->ep_in;
        w->in->num_bytes = MPS;
        if (usb_host_transfer_submit(w->in) != ESP_OK) {
            return -1;
        }
        w->in_pending = true;
    }
    if (xSemaphoreTake(w->in_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return 0;
    }
    w->in_pending = false;
    if (w->in->status != USB_TRANSFER_STATUS_COMPLETED) {
        return -1;
    }
    memcpy(dst, w->in->data_buffer, w->in->actual_num_bytes);
    return w->in->actual_num_bytes;
}

// Reads until `mark` appears. The tail is kept when the buffer overflows.
static bool cdc_wait(worker_t *w, char *buf, int size, const char *mark, int timeout_ms)
{
    const int64_t end = now_ms() + timeout_ms;
    int len = 0;
    buf[0] = 0;
    while (now_ms() < end) {
        if (len + MPS >= size) {
            memmove(buf, buf + len - size / 2, size / 2);
            len = size / 2;
        }
        int n = cdc_read(w, buf + len, 100);
        if (n < 0) {
            return false;
        }
        for (int i = 0; i < n; i++) {
            if (buf[len + i] == 0) {
                buf[len + i] = ' ';  // keep it a C string
            }
        }
        len += n;
        buf[len] = 0;
        if (strstr(buf, mark)) {
            return true;
        }
    }
    return false;
}

static const char *parse_reply(const char *buf, char *uid)
{
    char mac[16], version[128];
    int files;
    const char *p = strstr(buf, "PB|");
    if (!p || sscanf(p, "PB|%16[^|]|%15[^|]|%d|%127[^|]|", uid, mac, &files, version) != 4) {
        return "Wi-Fi не отвечает";  // the only step of the script that hardware can fail
    }
    if (strlen(mac) != 12 || strcmp(mac, "000000000000") == 0) {
        return "Wi-Fi не отвечает";
    }
    if (strncmp(version, s_hdr->version, strlen(s_hdr->version)) != 0) {
        return "другая прошивка";
    }
    if (files < (int)s_hdr->files) {
        return "не хватает файлов";
    }
    return NULL;
}

static const char *check_board(worker_t *w, char *uid)
{
    static char buf[2048];
    _Static_assert(WORKERS == 1, "buf is shared");

    // DTR on: MicroPython prints nothing until a terminal is present. The CDC
    // control interface is the one right before the data interface.
    if (control(w, 0x21, 0x22, 3, w->itf - 1, 0) != ESP_OK) {
        return "сбой связи";
    }
    bool raw = false;
    for (int i = 0; i < 6 && !raw; i++) {
        // Ctrl-C stops main.py, Ctrl-A enters the raw REPL.
        if (cdc_write(w, "\r\x03\x03", 3) != ESP_OK) {
            return "сбой связи";
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        if (cdc_write(w, "\r\x01", 2) != ESP_OK) {
            return "сбой связи";
        }
        raw = cdc_wait(w, buf, sizeof(buf), "raw REPL; CTRL-B to exit\r\n>", 2000);
    }
    if (!raw) {
        ESP_LOGE(TAG, "no raw REPL, got: %.150s", buf);
        return "MicroPython молчит";
    }
    if (cdc_write(w, CHECK_SCRIPT, sizeof(CHECK_SCRIPT) - 1) != ESP_OK || cdc_write(w, "\x04", 1) != ESP_OK) {
        return "сбой связи";
    }
    // Reply: OK<stdout>\x04<stderr>\x04>
    if (!cdc_wait(w, buf, sizeof(buf), "\x04>", 20000)) {
        return "проверка зависла";
    }
    const char *err = parse_reply(buf, uid);
    if (err) {
        ESP_LOGE(TAG, "check reply: %.180s", buf);
    }
    return err;
}

// ---------------------------------------------------------------- worker

// Starting an erase takes a moment and then runs without us, so it goes first.
// Next a check: it frees a socket. Writing is the long job.
// SLOT_FLASH here is a paused write; it is finished before another one starts.
static const slot_state_t k_priority[] = {SLOT_WAIT, SLOT_CHECK_WAIT, SLOT_FLASH, SLOT_ERASE};
#define PRIORITIES (sizeof(k_priority) / sizeof(k_priority[0]))

static slot_t *take_job(void)
{
    slot_t *job = NULL;
    const int64_t now = now_ms();
    lock();
    for (int pass = 0; pass < (int)PRIORITIES && !job; pass++) {
        for (int i = 0; i < MAX_SLOTS; i++) {
            slot_t *s = &s_slots[i];
            if (s->ui.state == k_priority[pass] && !s->busy && s->dev && !s->gone && now >= s->not_before &&
                (!job || s->not_before < job->not_before)) {
                job = s;
            }
        }
    }
    if (job) {
        job->busy = true;
    }
    unlock();
    return job;
}

static void set_state(slot_t *s, slot_state_t state)
{
    lock();
    s->ui.state = state;
    s->ui.percent = 0;
    unlock();
}

static void run_job(worker_t *w, slot_t *s)
{
    const slot_state_t job = s->ui.state;
    const bool check = job == SLOT_CHECK_WAIT;
    slot_state_t next = SLOT_REBOOT;
    bool paused = false;
    const char *err = NULL;
    char uid[17] = "";
    w->slot = s;
    w->dev = s->dev;
    w->in_pending = false;

    if (!find_interface(w, check ? USB_CLASS_CDC_DATA : USB_CLASS_VENDOR_SPEC)) {
        err = "нет USB-интерфейса";
    } else {
        esp_err_t claim = usb_host_interface_claim(s_client, w->dev, w->itf, 0);
        if (claim != ESP_OK) {
            // Most likely no free host channel: another board will release one.
            ESP_LOGW(TAG, "port %d: claim: %s", s->port, esp_err_to_name(claim));
            lock();
            s->not_before = now_ms() + 1000;
            s->busy = false;
            unlock();
            return;
        }
        if (check) {
            set_state(s, SLOT_CHECK);
            err = check_board(w, uid);
        } else if (job == SLOT_WAIT) {
            s->started = now_ms();
            set_state(s, SLOT_ERASE);
            err = erase_board(w);
            if (!err && s_overlap_failures < 2) {
                next = SLOT_ERASE;  // come back when it is done
            } else if (!err) {
                set_state(s, SLOT_FLASH);
                err = write_board(w, &paused);
            }
        } else {
            if (job != SLOT_FLASH) {
                set_state(s, SLOT_FLASH);
            }
            err = write_board(w, &paused);
            vTaskDelay(pdMS_TO_TICKS(err ? 500 : 0));  // see the wait below
            if (!s->gone) {
                s_overlap_failures = err ? s_overlap_failures + 1 : 0;
            }
        }

        if (w->in_pending) {
            cancel(w, w->ep_in, w->in_done);
            w->in_pending = false;
        }
        esp_err_t rel = usb_host_interface_release(s_client, w->dev, w->itf);
        if (rel != ESP_OK) {
            ESP_LOGE(TAG, "port %d: release: %s", s->port, esp_err_to_name(rel));
        }
    }

    // Transfers fail at once when a board is pulled out, but the hub reports it
    // up to 0.2 s later. Wait, to name the real reason.
    for (int i = 0; err && !s->gone && i < 10; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    bool repeat = false;
    int number = 0;
    if (!err && check) {
        number = registry_add(uid, &repeat);
        if (number < 0) {
            err = "счётчик не записан";
        }
    }

    lock();
    const int seconds = s->started ? (now_ms() - s->started) / 1000 : 0;
    if (err) {
        // After a reboot command the board leaves at once, so only a failed
        // job counts as pulled out early.
        set_error(s, s->gone ? gone_message(s) : err);
        s->deadline = now_ms() + GONE_ERROR_SHOW_MS;
    } else if (check) {
        s->ui.state = SLOT_OK;
        s->ui.number = number;
        s->ui.repeat = repeat;
        if (seconds) {
            s_last_seconds = seconds;
        }
        if (!repeat) {
            registry_count_board(clock_date(), seconds);
        }
        ESP_LOGI(TAG, "port %d: OK, number %d%s, %d s, id %s", s->port, number, repeat ? " (repeat)" : "", seconds, uid);
    } else if (paused) {
        s->not_before = 0;  // the state stays SLOT_FLASH
    } else if (next == SLOT_ERASE) {
        s->ui.state = SLOT_ERASE;
        s->not_before = s->erase_ack_due ? s->erase_started + ERASE_TYPICAL_MS : 0;
    } else {
        s->ui.state = SLOT_REBOOT;
        s->deadline = now_ms() + REBOOT_TIMEOUT_MS;
    }
    s->busy = false;
    unlock();
    usb_host_client_unblock(s_client);
}

static usb_transfer_t *alloc_transfer(size_t size, SemaphoreHandle_t *done)
{
    usb_transfer_t *t;
    ESP_ERROR_CHECK(usb_host_transfer_alloc(size, 0, &t));
    *done = xSemaphoreCreateBinary();
    assert(*done);
    t->callback = xfer_cb;
    t->context = *done;
    return t;
}

static void worker_task(void *arg)
{
    worker_t *w = calloc(1, sizeof(*w));
    assert(w);
    w->chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    assert(w->chunk);
    w->out = alloc_transfer(XFER_BYTES, &w->out_done);
    w->in = alloc_transfer(XFER_BYTES, &w->in_done);
    w->ctrl = alloc_transfer(64, &w->ctrl_done);
    for (;;) {
        slot_t *job = take_job();
        if (job) {
            run_job(w, job);
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

// ---------------------------------------------------------------- device list

static void client_event(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (xQueueSend(s_events, msg, 0) != pdTRUE) {
        ESP_LOGE(TAG, "event queue full");
    }
}

static void on_new_device(uint8_t addr)
{
    usb_device_handle_t dev;
    if (usb_host_device_open(s_client, addr, &dev) != ESP_OK) {
        return;  // already unplugged
    }
    const usb_device_desc_t *d;
    usb_device_info_t info;
    if (usb_host_get_device_descriptor(dev, &d) != ESP_OK || usb_host_device_info(dev, &info) != ESP_OK) {
        usb_host_device_close(s_client, dev);
        return;
    }
    ESP_LOGI(TAG, "device %04x:%04x on port %d", d->idVendor, d->idProduct, info.parent.port_num);
    if (d->idVendor != VID_RPI) {
        // Shown so that any USB device can be used to test a hub port or cable.
        lock();
        snprintf(s_link, sizeof(s_link), "не Pico: %04x:%04x", d->idVendor, d->idProduct);
        s_other_until = now_ms() + 5000;
        unlock();
        usb_host_device_close(s_client, dev);
        return;
    }

    lock();
    slot_t *s = NULL;
    for (int i = 0; i < MAX_SLOTS && !s; i++) {
        slot_t *t = &s_slots[i];
        if (t->ui.state != SLOT_FREE && !t->dev && t->parent == info.parent.dev_hdl && t->port == info.parent.port_num) {
            s = t;  // same socket: a rebooted board, or a new one after an error
        }
    }
    const bool rebooted = s && s->ui.state == SLOT_REBOOT;
    for (int i = 0; i < MAX_SLOTS && !s; i++) {
        if (s_slots[i].ui.state == SLOT_FREE) {
            s = &s_slots[i];
        }
    }
    if (!s) {
        unlock();
        usb_host_device_close(s_client, dev);
        return;
    }
    const int64_t started = rebooted ? s->started : 0;
    memset(s, 0, sizeof(*s));
    s->parent = info.parent.dev_hdl;
    s->port = info.parent.port_num;
    s->dev = dev;
    s->started = started;
    if (d->idProduct == PID_MICROPYTHON) {
        s->ui.state = SLOT_CHECK_WAIT;
        s->not_before = now_ms() + 500;  // boot and main.py
    } else if (d->idProduct == PID_BOOTSEL) {
        if (rebooted) {
            set_error(s, "не запустилась");
        } else {
            s->ui.state = SLOT_WAIT;
        }
    } else {
        set_error(s, d->idProduct == PID_RP2350_BOOTSEL ? "это Pico 2" : "незнакомая плата");
    }
    unlock();
}

static void on_gone(usb_device_handle_t dev)
{
    lock();
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (s_slots[i].dev == dev) {
            s_slots[i].gone = true;
            s_slots[i].hub_lost = !USB_DWC.hprt_reg.prtconnsts;
        }
    }
    unlock();
}

// Closes unplugged devices and expires timeouts.
static void housekeeping(void)
{
    const int64_t now = now_ms();
    for (int i = 0; i < MAX_SLOTS; i++) {
        slot_t *s = &s_slots[i];
        usb_device_handle_t close = NULL;
        lock();
        if (s->gone && !s->busy) {
            close = s->dev;
            s->dev = NULL;
            s->gone = false;
            if (s->ui.state == SLOT_ERASE || s->ui.state == SLOT_FLASH) {
                set_error(s, gone_message(s));
                s->deadline = now + GONE_ERROR_SHOW_MS;
            }
            const bool keep = s->ui.state == SLOT_REBOOT || (s->ui.state == SLOT_ERR && now < s->deadline);
            if (!keep) {
                s->ui.state = SLOT_FREE;
            }
        } else if (!s->dev && s->ui.state == SLOT_ERR && now >= s->deadline) {
            s->ui.state = SLOT_FREE;
        } else if (s->ui.state == SLOT_REBOOT && now >= s->deadline) {
            set_error(s, "не запустилась");
            s->deadline = now + GONE_ERROR_SHOW_MS;
        }
        unlock();
        if (close) {
            esp_err_t err = usb_host_device_close(s_client, close);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "close: %s", esp_err_to_name(err));
            }
        }
    }
}

// Electrical state of the ESP's own port, to tell "no hub" from "no board".
static void watch_link(void)
{
    static int last = -1;
    const usb_dwc_hprt_reg_t port = {.val = USB_DWC.hprt_reg.val};
    usb_host_lib_info_t info = {0};
    usb_host_lib_info(&info);
    if ((int)port.prtconnsts != last) {
        last = port.prtconnsts;
        ESP_LOGI(TAG, "hub %s", last ? "connected" : "disconnected");
    }
    lock();
    if (!port.prtconnsts) {
        strlcpy(s_link, "хаб не виден", sizeof(s_link));
    } else if (!info.num_devices) {
        strlcpy(s_link, "хаб не отвечает", sizeof(s_link));
    } else if (now_ms() >= s_other_until) {
        // Many USB-C hubs contain a device of their own, so 1 can mean "empty".
        snprintf(s_link, sizeof(s_link), "хаб есть, устройств: %d", info.num_devices - 1);
    }
    unlock();
}

static void client_task(void *arg)
{
    for (;;) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(50));
        usb_host_client_event_msg_t msg;
        while (xQueueReceive(s_events, &msg, 0) == pdTRUE) {
            if (msg.event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
                on_new_device(msg.new_dev.address);
            } else if (msg.event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
                on_gone(msg.dev_gone.dev_hdl);
                housekeeping();  // before the same socket can enumerate again
            }
        }
        housekeeping();
        watch_link();
    }
}

static void lib_task(void *arg)
{
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
    }
}

void flasher_start(void)
{
    s_events = xQueueCreate(32, sizeof(usb_host_client_event_msg_t));
    assert(s_events);
#if USB_DEBUG_LOG
    static const char *const tags[] = {"HUB", "EXT_HUB", "EXT_PORT", "ENUM"};
    for (int i = 0; i < 4; i++) {
        esp_log_level_set(tags[i], ESP_LOG_DEBUG);
    }
#endif
    const usb_host_config_t host = {.intr_flags = ESP_INTR_FLAG_LEVEL1};
    ESP_ERROR_CHECK(usb_host_install(&host));
    const usb_host_client_config_t client = {
        .max_num_event_msg = 16,
        .async = {.client_event_callback = client_event},
    };
    ESP_ERROR_CHECK(usb_host_client_register(&client, &s_client));
    s_lock = xSemaphoreCreateMutex();
    assert(s_lock);
    xTaskCreatePinnedToCore(lib_task, "usb_lib", 4096, NULL, 10, NULL, 0);
    xTaskCreatePinnedToCore(client_task, "usb_client", 4096, NULL, 9, NULL, 0);
    for (int i = 0; i < WORKERS; i++) {
        xTaskCreatePinnedToCore(worker_task, "worker", 6144, NULL, 5, NULL, 1);
    }
}
