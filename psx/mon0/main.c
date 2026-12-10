/*
 * mon0: minimal test payload. Runs from the kernel gap (0x8000C160..0x8000DFFF) after the takeover.
 * Says hello over TTY, then echoes every byte the host puts in the RX ring back out over TTY, which
 * exercises both directions of the pipe.
 */
#include "pipe.h"

static unsigned long st(unsigned long off)
{
    unsigned long a, b;

    do {
        a = PIPE_U32(PIPE_STATUS + off);
        b = PIPE_U32(PIPE_STATUS + off);
    } while (a != b);
    return a;
}

static void puts_tty(char *s)
{
    while (*s)
        PIPE_U8(PIPE_W_TTY) = *s++;
}

void mon_main(void)
{
    unsigned long tail = 0, head;

    puts_tty("mon0: up (kernel ready, shell skipped)\n");
    PIPE_U32(PIPE_W_EVENT) = EV_MON_UP;
    for (;;) {
        head = st(ST_RX_HEAD);
        if (tail == head)
            continue;
        while (tail != head) {
            PIPE_U8(PIPE_W_TTY) = PIPE_U8(PIPE_RING + (tail & (PIPE_RING_SIZE - 1)));
            tail++;
        }
        PIPE_U32(PIPE_W_RX_TAIL) = tail;        /* only when it moved: every register write is an event */
    }
}
