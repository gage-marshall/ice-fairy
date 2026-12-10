/*
 * PSX-PIO pipe: L1 window definitions (docs/protocol.md). For C code built with newscc.
 *
 * The window is accessed through KSEG1 (0xBF000000): uncached, so code that runs from it and data read
 * from it never go stale. Every access is a bus cycle; 32-bit accesses are four byte cycles, little-endian.
 */
#ifndef PIPE_H
#define PIPE_H

#define PIPE_BASE        0xBF000000

/* R space */
#define PIPE_RING        0x0800          /* RX ring, 1024 bytes */
#define PIPE_RING_SIZE   1024
#define PIPE_STATUS      0x0C00
#define PIPE_APERTURE    0x1000          /* mapped page, 4096 bytes */
#define PIPE_PAGE_SIZE   4096

/* STATUS fields (byte offsets within the STATUS block) */
#define ST_MAGIC         0x00            /* 'PIPE' */
#define ST_VERSION       0x04
#define ST_FLAGS         0x08            /* bit 0 host, bit 1 irq, bit 2 page miss */
#define ST_PAGE_MAPPED   0x0C
#define ST_RX_HEAD       0x10
#define ST_TX_LIMIT      0x14
#define ST_TIME_US       0x18
#define PIPE_MAGIC       0x45504950

/* W space */
#define PIPE_W_PAGE      0x0F00
#define PIPE_W_RX_TAIL   0x0F04
#define PIPE_W_IRQ_CTRL  0x0F08
#define PIPE_W_TTY       0x0F0C
#define PIPE_W_EVENT     0x0F10
#define PIPE_W_STREAM    0x1000

#define PIPE_U32(off)    (*(volatile unsigned long *)(PIPE_BASE + (off)))
#define PIPE_U8(off)     (*(volatile unsigned char *)(PIPE_BASE + (off)))

/* EVENT codes */
#define EV_STAGE0_START  0x53540000      /* 'ST' 0000 */
#define EV_STAGE0_DONE   0x53540001
#define EV_STAGE0_NOPIPE 0x535400F0      /* no board answering: plain boot */
#define EV_STAGE0_MISS   0x535400F1      /* payload page missing: plain boot */
#define EV_STAGE0_BIG    0x535400F2      /* payload header invalid: plain boot */
#define EV_MON_UP        0x4D4E0001      /* 'MN' 0001 */

/* the payload stage 0 loads (docs/protocol.md "Boot sequence") */
#define PAYLOAD_PAGE0    0xB0070000
#define PAYLOAD_HDR      16              /* u32 size, u32 load_addr, u32 entry, u32 reserved */

#endif
