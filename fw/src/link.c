/*
 * L2: the board <-> host link over USB CDC (docs/protocol.md).
 *   frame = A5 5A | op | flags | seq(2) | len(4) | payload | crc32(op..payload)
 * Host-bound frames go through `out`, a byte FIFO drained into TinyUSB as the endpoint frees up; its free
 * space is what the PSX's tx_limit grants, so STREAM bytes can never be dropped.
 */
#include <string.h>

#include "pico/bootrom.h"
#include "pico/time.h"
#include "pipe.h"
#include "tusb.h"

#if PICO_RP2040
#define OUT_SIZE (16 * 1024u)           /* host-bound buffer */
#else
#define OUT_SIZE (32 * 1024u)           /* host-bound buffer */
#endif
#define IN_SIZE  (8 * 1024u)            /* largest host frame: PUT_PAGE, 4 + 4096 + 14 */

static uint8_t out[OUT_SIZE];
static uint32_t out_head, out_tail;     /* free-running */
static uint8_t in[IN_SIZE];
static uint32_t in_len;
static uint8_t run_op;
static uint8_t run[2048];
static uint32_t run_len;
static uint32_t crc_table[256];

static uint32_t crc32_update(uint32_t c, const uint8_t *p, uint32_t n)
{
    while (n--)
        c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c;
}

uint32_t link_run_pending(void) { return run_len; }

/* Room left, keeping 64 bytes back. link_send() may use those 64, so this has to stop at 0: unsigned, it
   wrapped to ~4 G, tx_limit() handed the PSX that much credit, and the next frame was dropped. */
uint32_t link_out_free(void)
{
    uint32_t used = out_head - out_tail;
    return used + 64 >= OUT_SIZE ? 0 : OUT_SIZE - used - 64;
}

static void out_put(const void *src, uint32_t n)
{
    const uint8_t *p = src;
    while (n--)
        out[out_head++ % OUT_SIZE] = *p++;
}

void link_send(uint8_t op, uint8_t flags, uint16_t seq, const void *payload, uint32_t len)
{
    uint8_t h[10] = {0xA5, 0x5A, op, flags, seq, seq >> 8, len, len >> 8, len >> 16, len >> 24};
    uint32_t crc;

    if (!tud_cdc_connected() || len + 14 > link_out_free() + 64)
        return;                         /* no host listening (or no room): like the shim, bytes go nowhere */
    crc = crc32_update(0xFFFFFFFFu, h + 2, 8);
    crc = crc32_update(crc, payload, len) ^ 0xFFFFFFFFu;
    out_put(h, 10);
    out_put(payload, len);
    out_put(&crc, 4);
}

void link_reply(uint8_t op, uint16_t seq, bool ok, const void *payload, uint32_t len)
{
    link_send(op, FLAG_REPLY | (ok ? 0 : FLAG_ERROR), seq, payload, len);
}

void link_flush_run(void)
{
    if (run_len)
        link_send(run_op, 0, 0, run, run_len);
    run_len = 0;
}

void link_tx_byte(uint8_t op, uint8_t byte)
{
    if (run_op != op || run_len == sizeof(run))
        link_flush_run();
    run_op = op;
    run[run_len++] = byte;
}

static void parse_in(void)
{
    uint32_t pos = 0;
    for (;;) {
        while (pos + 1 < in_len && !(in[pos] == 0xA5 && in[pos + 1] == 0x5A))
            pos++;
        if (in_len - pos < 10)
            break;
        const uint8_t *h = in + pos;
        uint32_t len = h[6] | h[7] << 8 | h[8] << 16 | (uint32_t)h[9] << 24;
        if (len + 14 > IN_SIZE) {
            pos += 2;
            continue;
        }
        if (in_len - pos < 14 + len)
            break;
        uint32_t crc = h[10 + len] | h[11 + len] << 8 | h[12 + len] << 16 | (uint32_t)h[13 + len] << 24;
        if (crc != (crc32_update(0xFFFFFFFFu, h + 2, 8 + len) ^ 0xFFFFFFFFu)) {
            pos += 2;
            continue;
        }
        if (h[2] == OP_BOOTSEL) {
            link_reply(OP_BOOTSEL, h[4] | h[5] << 8, true, 0, 0);
            tud_cdc_write_flush();
            sleep_ms(50);
            reset_usb_boot(0, 0);       /* the board shows up as a USB drive for a new UF2 */
        }
        win_handle(h[2], h[4] | h[5] << 8, h + 10, len);
        pos += 14 + len;
    }
    memmove(in, in + pos, in_len - pos);
    in_len -= pos;
}

void link_poll(void)
{
    tud_task();
    if (tud_cdc_available()) {
        in_len += tud_cdc_read(in + in_len, IN_SIZE - in_len);
        parse_in();
        if (in_len == IN_SIZE)
            in_len = 0;                 /* garbage that never synced */
    }
    /* A partial run goes out only once the buffer has drained: under load it grows to a full 2048-byte
       frame instead, which keeps the per-frame overhead inside what tx_limit() reserves for it (flushing
       on every pass sent 112-byte frames, 12% overhead, and long replies lost their last frame). */
    if (out_head == out_tail)
        link_flush_run();
    uint32_t n = out_head - out_tail;
    if (n && tud_cdc_connected()) {
        uint32_t room = tud_cdc_write_available();
        uint32_t chunk = out_tail % OUT_SIZE + n > OUT_SIZE ? OUT_SIZE - out_tail % OUT_SIZE : n;
        if (chunk > room)
            chunk = room;
        if (chunk) {
            tud_cdc_write(out + out_tail % OUT_SIZE, chunk);
            out_tail += chunk;
            tud_cdc_write_flush();
        }
    } else if (!tud_cdc_connected()) {
        out_head = out_tail = 0;        /* nobody listening: drop, and let the PSX keep going */
    }
}

void link_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
    tud_init(0);
}
