/*
 * Digital/analog pad in port 1 over SIO0, polled: select, 01 42 00 00 00 (+ analog bytes),
 * deselect. The pad acknowledges each byte; we wait a fixed ~20 us instead of watching /ACK.
 */
#include "pad.h"

#define JOY_DATA (*(volatile unsigned char *)0x1F801040)
#define JOY_STAT (*(volatile unsigned short *)0x1F801044)
#define JOY_MODE (*(volatile unsigned short *)0x1F801048)
#define JOY_CTRL (*(volatile unsigned short *)0x1F80104A)
#define JOY_BAUD (*(volatile unsigned short *)0x1F80104E)

unsigned short pad_held, pad_pressed;
int pad_present;
static int repeat;

static void delay(int n)
{
    volatile int i;
    for (i = 0; i < n; i++)
        ;
}

static int xfer(int b)
{
    int t = 0;

    while (!(JOY_STAT & 1))
        ;
    JOY_DATA = b;
    while (!(JOY_STAT & 2))
        if (++t > 20000)
            return -1;
    b = JOY_DATA;
    delay(150);
    return b;
}

void pad_init(void)
{
    JOY_CTRL = 0x40;                /* reset */
    JOY_BAUD = 0x88;                /* 250 kHz */
    JOY_MODE = 0x000D;              /* 8 bits, x64 */
    JOY_CTRL = 0;
    pad_held = pad_pressed = 0;
}

static unsigned short read_pad(void)
{
    int id, lo, hi, n;

    while (JOY_STAT & 2)
        (void)JOY_DATA;
    JOY_CTRL = 0x0003;              /* TX on, select port 1 */
    delay(300);
    xfer(0x01);
    id = xfer(0x42);
    if (xfer(0x00) != 0x5A) {
        JOY_CTRL = 0;
        pad_present = 0;
        return 0;
    }
    lo = xfer(0x00);
    hi = xfer(0x00);
    for (n = (id & 15) * 2 - 2; n > 0; n--)    /* analog sticks: not used yet */
        xfer(0x00);
    JOY_CTRL = 0;
    pad_present = 1;
    return ~(lo | hi << 8) & 0xFFFF;
}

void pad_poll(void)
{
    unsigned short now = read_pad();
    unsigned short dirs = PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT;

    pad_pressed = now & ~pad_held;
    if (now & dirs & pad_held) {    /* held direction: repeat after 18 frames, then every 5 */
        if (++repeat >= 18) {
            pad_pressed |= now & dirs;
            repeat = 13;
        }
    } else
        repeat = 0;
    pad_held = now;
}

/* the ID byte of the device in a port (0 or 1), -1 if nothing answers */
int pad_id(int port)
{
    int id, n;

    while (JOY_STAT & 2)
        (void)JOY_DATA;
    JOY_CTRL = 0x0003 | port << 13;
    delay(300);
    xfer(0x01);
    id = xfer(0x42);
    if (xfer(0x00) != 0x5A) {
        JOY_CTRL = 0;
        return -1;
    }
    for (n = (id & 15) * 2; n > 0; n--)
        xfer(0x00);
    JOY_CTRL = 0;
    return id;
}

/* read one 128-byte memory card frame: 0 ok, -1 no card, -2 bad checksum or end byte */
int mc_read(int port, int frame, unsigned char *buf)
{
    int i, chk, r;

    while (JOY_STAT & 2)
        (void)JOY_DATA;
    JOY_CTRL = 0x0003 | port << 13;
    delay(300);
    xfer(0x81);
    xfer(0x52);                         /* 'R' */
    if (xfer(0x00) != 0x5A) {
        JOY_CTRL = 0;
        delay(2000);
        return -1;
    }
    xfer(0x00);                         /* 5Dh */
    xfer(frame >> 8);
    xfer(frame & 0xFF);
    xfer(0x00);                         /* 5Ch */
    xfer(0x00);                         /* 5Dh */
    chk = (xfer(0x00) & 0xFF);          /* frame MSB, echoed */
    chk ^= (xfer(0x00) & 0xFF);         /* frame LSB */
    for (i = 0; i < 128; i++) {
        buf[i] = xfer(0x00);
        chk ^= buf[i];
    }
    r = (xfer(0x00) & 0xFF) != chk;     /* checksum */
    r |= xfer(0x00) != 'G';             /* end byte */
    JOY_CTRL = 0;
    delay(2000);
    return r ? -2 : 0;
}

/* write one 128-byte memory card frame: 0 ok, -1 no card, -2 bad checksum, -3 bad sector.
   The card takes a moment to program the flash, so a pause follows. */
int mc_write(int port, int frame, unsigned char *buf)
{
    int i, chk, end;

    while (JOY_STAT & 2)
        (void)JOY_DATA;
    JOY_CTRL = 0x0003 | port << 13;
    delay(300);
    xfer(0x81);
    xfer(0x57);                         /* 'W' */
    if (xfer(0x00) != 0x5A) {
        JOY_CTRL = 0;
        delay(2000);
        return -1;
    }
    xfer(0x00);                         /* 5Dh */
    xfer(frame >> 8);
    xfer(frame & 0xFF);
    chk = (frame >> 8) ^ (frame & 0xFF);
    for (i = 0; i < 128; i++) {
        xfer(buf[i]);
        chk ^= buf[i];
    }
    xfer(chk & 0xFF);
    xfer(0x00);                         /* 5Ch */
    xfer(0x00);                         /* 5Dh */
    end = xfer(0x00) & 0xFF;
    JOY_CTRL = 0;
    delay(60000);                       /* ~10 ms: let the write finish */
    return end == 'G' ? 0 : end == 'N' ? -2 : -3;
}
