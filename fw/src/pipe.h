/* The pipe's L1 window and L2 link (docs/protocol.md), shared between window.c and link.c. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FW_VERSION      1
#define PROTO_VERSION   1
#define PAGE_SIZE       4096u
#if PICO_RP2040                 /* 264 KB of SRAM: the page store is what gives */
#define PAGE_SLOTS      16u     /* board page store (64 KB; HELLO reports it, the host adapts) */
#else
#define PAGE_SLOTS      48u     /* board page store (192 KB; HELLO reports it) */
#endif
#define RING_SIZE       1024u

/* L2 ops */
enum {
    OP_HELLO = 0x01, OP_SET_BOOT = 0x02, OP_PUT_PAGE = 0x03, OP_DROP_PAGES = 0x04, OP_RX_PUT = 0x05,
    OP_RESET = 0x06, OP_IRQ = 0x07, OP_STATUS = 0x08, OP_SET_TIMING = 0x09, OP_CAPTURE = 0x10,
    OP_BOOTSEL = 0x0F,          /* board only: reboot the RP2040/RP2350 into its USB bootloader (for flashing) */
    OP_TX_DATA = 0x81, OP_TTY = 0x82, OP_EVENT = 0x83, OP_CONSOLE_STATE = 0x84, OP_CAPTURE_DATA = 0x85,
    OP_OVERFLOW = 0x86,
};
enum { FLAG_REPLY = 1, FLAG_ERROR = 2 };

/* window.c */
void win_init(void);
void win_poll(void);                                    /* drain bus writes, timers, IRQ, console state */
void win_handle(uint8_t op, uint16_t seq, const uint8_t *p, uint32_t len);

/* link.c */
void link_init(void);
void link_poll(void);
void link_send(uint8_t op, uint8_t flags, uint16_t seq, const void *payload, uint32_t len);
void link_reply(uint8_t op, uint16_t seq, bool ok, const void *payload, uint32_t len);
uint32_t link_out_free(void);                           /* room in the host-bound buffer */
uint32_t link_run_pending(void);                        /* PSX bytes batched but not yet framed */
void link_tx_byte(uint8_t op, uint8_t byte);            /* STREAM (OP_TX_DATA) / TTY bytes, batched */
void link_flush_run(void);

/* capture.c: logic analyzer */
bool cap_start(uint8_t trigger, uint32_t samples, uint32_t divider);
void cap_poll(void);
