/*
 * Stage 0, part 2: load the payload through the pipe and arm the takeover.
 *
 * Runs in place from the EXP1 window (KSEG1) at BIOS pre-boot time. It must not write memory it owns:
 * this code has no .data or .bss (the window is read-only to the PSX; a store into it would land in the
 * board's write space). Locals live on the BIOS stack.
 *
 * 1. Check that a board answers (STATUS magic). If not, return: the console boots normally.
 * 2. Copy the payload from pages 0xB0070000.. to its load address. Page 0 starts with a 16-byte header
 *    { u32 size, u32 load_addr, u32 entry, u32 reserved }, and the payload bytes follow it.
 * 3. Point the debug exception vector (0x80000040) at the payload's entry and arm a COP0 execution
 *    breakpoint at 0x80030000, where run_shell() jumps once the kernel is up (main.c:556). The BIOS
 *    leaves 0x80000040 alone (InstallExceptionHandlers writes 0x80000080 and 0x80000000 only).
 * 4. Return to the BIOS, which initializes the kernel and hits the breakpoint.
 */
#include "pipe.h"

extern void cop0_set_bpc(unsigned long addr);
extern void cop0_set_bpcm(unsigned long mask);
extern void cop0_set_dcic(unsigned long dcic);

#define SHELL_ENTRY     0x80030000
#define DEBUG_VECTOR    0xA0000040      /* 0x80000040 through the uncached alias */
#define DCIC_EXEC_BREAK 0xE1800000      /* TR | UD | KD | PCE | DE: break on execute in any mode */
#define MAP_TRIES       200000          /* ~0.3 s at BIOS bus timing */

/* Counters and page_mapped can change between the four byte reads of a lw: read until stable. */
static unsigned long st(unsigned long off)
{
    unsigned long a, b;

    do {
        a = PIPE_U32(PIPE_STATUS + off);
        b = PIPE_U32(PIPE_STATUS + off);
    } while (a != b);
    return a;
}

static int map_page(unsigned long id)
{
    long n;

    PIPE_U32(PIPE_W_PAGE) = id;
    for (n = 0; n < MAP_TRIES; n++) {
        if (st(ST_PAGE_MAPPED) == id)
            return 1;
    }
    return 0;
}

/* Copy n bytes (n a multiple of 4) from aperture offset `from` to dst. */
static void copy_out(volatile unsigned long *dst, unsigned long from, unsigned long n)
{
    volatile unsigned long *src = &PIPE_U32(PIPE_APERTURE + from);

    for (; n != 0; n -= 4)
        *dst++ = *src++;
}

void stage0_main(void)
{
    unsigned long size, load, entry, left, n, page, off;
    volatile unsigned long *dst;

    /* Slow EXP1 reads (read delay 3 -> 15, ~112 -> ~500 ns strobes) before anything else: at the BIOS's
       timing the RP2040 board serves a wrong word about once in 11,000 reads, and this code runs from the
       window (bring-up log, 2026-12-24). The monitor keeps the setting. */
    *(volatile unsigned long *)0xBF801008 = 0x001324FF;
    PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_START;
    if (st(ST_MAGIC) != PIPE_MAGIC) {
        PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_NOPIPE;
        return;
    }

    if (!map_page(PAYLOAD_PAGE0)) {
        PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_MISS;
        return;
    }
    size = PIPE_U32(PIPE_APERTURE + 0);
    load = PIPE_U32(PIPE_APERTURE + 4);
    entry = PIPE_U32(PIPE_APERTURE + 8);
    /* the payload must be a whole number of words and land in RAM (KSEG0) */
    if ((size & 3) || (load & 3) || (load >> 24) != 0x80 || (entry >> 28) != 0x8) {
        PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_BIG;
        return;
    }

    /* write through the uncached alias: nothing of the payload is in the I-cache yet */
    dst = (volatile unsigned long *)(load | 0x20000000);
    page = PAYLOAD_PAGE0;
    off = PAYLOAD_HDR;
    for (left = size; left != 0; left -= n) {
        n = PIPE_PAGE_SIZE - off;
        if (n > left)
            n = left;
        copy_out(dst, off, n);
        dst += n >> 2;
        off = 0;
        if (left - n != 0 && !map_page(++page)) {
            PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_MISS;
            return;
        }
    }

    /* debug vector: j entry; nop */
    ((volatile unsigned long *)DEBUG_VECTOR)[0] = 0x08000000 | ((entry >> 2) & 0x03FFFFFF);
    ((volatile unsigned long *)DEBUG_VECTOR)[1] = 0;

    cop0_set_bpc(SHELL_ENTRY);
    cop0_set_bpcm(0xFFFFFFFF);
    cop0_set_dcic(DCIC_EXEC_BREAK);

    PIPE_U32(PIPE_W_EVENT) = EV_STAGE0_DONE;
}
