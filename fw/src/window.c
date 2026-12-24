/*
 * L1: the EXP1 window as the PSX sees it (docs/protocol.md). The emulator shim (emu/pipe-cart.patch)
 * implements the same semantics; keep the two in step.
 *
 *   R 0x0000-0x07FF boot image   0x0800 RX ring   0x0C00 STATUS   0x1000 page aperture
 *   W 0x0F00 PAGE  0x0F04 RX_TAIL  0x0F08 IRQ_CTRL  0x0F0C TTY  0x0F10 EVENT  0x1000-0x1FFF STREAM
 */
#include <string.h>

#include "bus.h"
#include "pico/time.h"
#include "pipe.h"

static uint8_t boot[0x800];
static uint8_t ring[RING_SIZE];
static uint32_t rx_head, rx_tail;
static uint8_t pages[PAGE_SLOTS][PAGE_SIZE];
static uint32_t page_id[PAGE_SLOTS];
static bool page_used[PAGE_SLOTS];
static uint32_t mapped = 0xFFFFFFFFu;
static int mapped_slot = -1;
static bool page_miss;
static uint32_t tx_count;               /* PSX bytes (STREAM + TTY) received */
static bool irq_enable, irq_asserted;
static uint8_t irq_mode;                /* 0 auto, 1 forced on, 2 forced off */
static uint32_t timing_hint, min_write_delay = 8;
static uint8_t reg_bytes[0x20];
static uint64_t reset_release_at;       /* 0: not pulsing */
static bool reset_held;
static int console_state = -1;
static uint32_t status_cache[10];
static uint64_t next_time_update;

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* ------------------------------------------------------------------------------------- R space */

/* credit: the PSX may have as many bytes in flight as the host-bound buffer can still take. The bytes go out
   as frames of up to 2048 (14 bytes of header and CRC each), and events in between cut a run short and add
   their own frames: leave room for those, or link_send drops the last frame of a long reply (seen on the
   RP2040's 16 KB buffer with any reply of 16 KB or more). */
#define TX_FRAME_OVERHEAD 14u
#define TX_EVENT_SLACK    256u          /* several event frames (26 bytes) and the cut runs they cause */
static uint32_t tx_limit(void)
{
    uint32_t free = link_out_free(), pending = link_run_pending(), room;

    if (free <= TX_EVENT_SLACK)
        return tx_count;
    room = free - TX_EVENT_SLACK;
    room -= (room / 2048u + 1u) * TX_FRAME_OVERHEAD;           /* headers for the frames this room becomes */
    return room > pending ? tx_count + room - pending : tx_count;
}

static uint32_t status_field(int i)
{
    switch (i) {
    case 0: return 0x45504950;                                  /* 'PIPE' */
    case 1: return PROTO_VERSION;
    case 2: return 1u | (irq_asserted ? 2u : 0) | (page_miss ? 4u : 0);
    case 3: return mapped;
    case 4: return rx_head;
    case 5: return tx_limit();
    case 6: return (uint32_t)time_us_64();
    case 7: return timing_hint;
    case 8: return min_write_delay;
    case 9: return PAGE_SIZE;
    }
    return 0;
}

/* Rewrite STATUS fields that changed. Each field is four table entries; the PSX's torn-read rule covers
   the moment in between. */
static void refresh_status(bool with_time)
{
    for (int i = 0; i < 10; i++) {
        if (i == 6 && !with_time)
            continue;
        uint32_t v = status_field(i);
        if (v != status_cache[i]) {
            uint8_t b[4];
            put32(b, v);
            bus_set_bytes(0x0C00 + 4 * i, b, 4);
            status_cache[i] = v;
        }
    }
}

static void map_slot(int slot)
{
    mapped_slot = slot;
    if (slot >= 0) {
        bus_set_bytes(0x1000, pages[slot], PAGE_SIZE);      /* ~30 us */
        mapped = page_id[slot];
    } else {
        static const uint8_t zero[PAGE_SIZE];
        bus_set_bytes(0x1000, zero, PAGE_SIZE);
        mapped = 0xFFFFFFFFu;
    }
}

static int find_page(uint32_t id)
{
    for (int i = 0; i < (int)PAGE_SLOTS; i++)
        if (page_used[i] && page_id[i] == id)
            return i;
    return -1;
}

/* ------------------------------------------------------------------------------------- events */

static void event(uint32_t reg, uint32_t value)
{
    uint8_t p[12];
    link_flush_run();           /* keep events ordered with the stream bytes around them */
    put32(p, reg);
    put32(p + 4, value);
    put32(p + 8, (uint32_t)time_us_64());
    link_send(OP_EVENT, 0, 0, p, 12);
}

/* /IRQ10 follows "messages pending" (auto mode). The PSX's interrupt controller latches edges, so the line
   must go high again once the ring drains: a line left low after messages the PSX consumed without taking
   the interrupt (e.g. polled by an idle loop with interrupts off) would never interrupt again. */
static void update_irq(void)
{
    bool want = irq_mode == 1 || (irq_mode == 0 && irq_enable && rx_head != rx_tail);
    if (want && !irq_asserted) {
        irq_asserted = true;
        bus_drive_irq10(1);
    } else if (!want && irq_asserted) {
        irq_asserted = false;
        bus_drive_irq10(0);
    }
}

/* ------------------------------------------------------------------------------------- W space */

static void commit(uint32_t off, uint32_t v)
{
    int s;
    switch (off) {
    case 0x0F00:                                                /* PAGE */
        s = find_page(v);
        if (s >= 0) {
            map_slot(s);
            page_miss = false;
            event(0x0F00, v);
        } else {
            page_miss = true;
            event(0x80000F00, v);
        }
        break;
    case 0x0F04:                                                /* RX_TAIL */
        rx_tail = v;
        event(0x0F04, v);
        break;
    case 0x0F08:                                                /* IRQ_CTRL */
        irq_enable = v & 1;
        if ((v & 2) && irq_asserted) {
            irq_asserted = false;
            bus_drive_irq10(0);         /* release; update_irq() re-asserts (a new edge) if still pending */
        }
        event(0x0F08, v);
        break;
    case 0x0F10:                                                /* EVENT */
        event(0x0F10, v);
        break;
    }
    update_irq();
}

static void on_write(uint32_t off, uint8_t v)
{
    if (off >= 0x1000 || (off >= 0x0F0C && off <= 0x0F0F)) {   /* STREAM / TTY */
        link_tx_byte(off >= 0x1000 ? OP_TX_DATA : OP_TTY, v);
        tx_count++;
        return;
    }
    if (off >= 0x0F00 && off < 0x0F20) {
        reg_bytes[off - 0x0F00] = v;
        if ((off & 3) == 3)
            commit(off & ~3u, le32(&reg_bytes[(off & ~3u) - 0x0F00]));
    }
}

/* ------------------------------------------------------------------------------------- poll */

void win_poll(void)
{
    static uint32_t w[256];
    static uint32_t last_overflows;
    uint32_t n;

    while ((n = bus_take_writes(w, 256)) != 0)
        for (uint32_t i = 0; i < n; i++)
            on_write(w[i] >> 8, w[i] & 0xFF);
    if (bus_write_overflows() != last_overflows) {
        last_overflows = bus_write_overflows();
        link_send(OP_OVERFLOW, 0, 0, &last_overflows, 4);
    }

    uint64_t now = time_us_64();
    if (reset_release_at && now >= reset_release_at) {
        reset_release_at = 0;
        bus_drive_reset(0);
    }
    int state = bus_reset_line_low() ? 0 : 1;
    if (state != console_state) {
        uint8_t b = state;
        if (state == 0)
            tx_count = 0;               /* the PSX counts from 0 after every reset (mon.c's tx_count): keep
                                           tx_limit in the same numbering, or its credit is never short */
        console_state = state;
        link_send(OP_CONSOLE_STATE, 0, 0, &b, 1);
    }
    update_irq();
    bool with_time = now >= next_time_update;
    if (with_time)
        next_time_update = now + 1000;
    refresh_status(with_time);
}

/* ------------------------------------------------------------------------------------- host requests */

void win_handle(uint8_t op, uint16_t seq, const uint8_t *p, uint32_t len)
{
    uint8_t r[48];
    int s;

    switch (op) {
    case OP_HELLO:
        put32(r, FW_VERSION);
        put32(r + 4, PROTO_VERSION);
        put32(r + 8, PAGE_SLOTS);
#ifdef PIPE_EMULATOR
        put32(r + 12, 1);               /* flags: bit 0 = emulator (this code compiled into the shim) */
#elif PICO_RP2040
        put32(r + 12, 2);               /* flags: bit 0 = emulator, bit 1 = RP2040 (else RP2350) */
#else
        put32(r + 12, 0);               /* flags: bit 0 = emulator, bit 1 = RP2040 (else RP2350) */
#endif
        link_reply(op, seq, true, r, 16);
        console_state = -1;             /* re-announce the console state to the new host */
        break;
    case OP_SET_BOOT:
        if (len > sizeof(boot))
            return link_reply(op, seq, false, 0, 0);
        memset(boot, 0, sizeof(boot));
        memcpy(boot, p, len);
        bus_set_bytes(0, boot, sizeof(boot));
        link_reply(op, seq, true, 0, 0);
        break;
    case OP_PUT_PAGE: {
        if (len != 4 + PAGE_SIZE)
            return link_reply(op, seq, false, 0, 0);
        uint32_t id = le32(p);
        s = find_page(id);
        for (int i = 0; s < 0 && i < (int)PAGE_SLOTS; i++)
            if (!page_used[i])
                s = i;
        if (s < 0)
            return link_reply(op, seq, false, 0, 0);
        memcpy(pages[s], p + 4, PAGE_SIZE);
        page_id[s] = id;
        page_used[s] = true;
        if (s == mapped_slot)
            map_slot(s);
        link_reply(op, seq, true, 0, 0);
        break;
    }
    case OP_DROP_PAGES:
        for (uint32_t i = 0; i + 4 <= len; i += 4) {
            s = find_page(le32(p + i));
            if (s >= 0) {
                page_used[s] = false;
                if (s == mapped_slot)
                    map_slot(-1);
            }
        }
        link_reply(op, seq, true, 0, 0);
        break;
    case OP_RX_PUT:
        if (len > RING_SIZE - (rx_head - rx_tail))
            return link_reply(op, seq, false, 0, 0);
        for (uint32_t i = 0; i < len; i++) {
            ring[(rx_head + i) % RING_SIZE] = p[i];
            bus_set_byte(0x0800 + (rx_head + i) % RING_SIZE, p[i]);
        }
        rx_head += len;                 /* after the bytes: the PSX never sees head ahead of data */
        refresh_status(false);
        update_irq();
        link_reply(op, seq, true, 0, 0);
        break;
    case OP_RESET: {
        if (len < 2)
            return link_reply(op, seq, false, 0, 0);
        uint16_t ms = p[0] | p[1] << 8;
        if (ms == 0) {
            reset_held = true;
            reset_release_at = 0;
            bus_drive_reset(1);
        } else if (ms == 0xFFFF) {
            reset_held = false;
            bus_drive_reset(0);
        } else {
            bus_drive_reset(1);
            reset_release_at = time_us_64() + (uint64_t)ms * 1000;
        }
        link_reply(op, seq, true, 0, 0);
        break;
    }
    case OP_IRQ:
        if (len < 1 || p[0] > 2)
            return link_reply(op, seq, false, 0, 0);
        irq_mode = p[0];
        if (irq_mode == 2 && irq_asserted) {
            irq_asserted = false;
            bus_drive_irq10(0);
        }
        update_irq();
        link_reply(op, seq, true, 0, 0);
        break;
    case OP_STATUS: {
        int used = 0;
        for (int i = 0; i < 10; i++)
            put32(r + 4 * i, status_field(i));
        for (int i = 0; i < (int)PAGE_SLOTS; i++)
            used += page_used[i];
        put32(r + 40, console_state == 1);
        put32(r + 44, used);
        link_reply(op, seq, true, r, 48);
        break;
    }
    case OP_SET_TIMING:
        if (len < 8)
            return link_reply(op, seq, false, 0, 0);
        timing_hint = le32(p);
        min_write_delay = le32(p + 4);
        link_reply(op, seq, true, 0, 0);
        break;
    case OP_CAPTURE:
        if (len < 9)
            return link_reply(op, seq, false, 0, 0);
        link_reply(op, seq, cap_start(p[0], le32(p + 1), le32(p + 5)), 0, 0);
        break;
    default:
        link_reply(op, seq, false, 0, 0);
        break;
    }
}

void win_init(void)
{
    bus_set_bytes(0, boot, sizeof(boot));       /* empty: no license, so the console boots normally */
    for (int i = 0; i < 10; i++)
        status_cache[i] = ~status_field(i);     /* force the first write */
    refresh_status(true);
}
