/*
 * CD-ROM controller, polled (psx-spx "CDROM Controller I/O Ports"):
 *   1F801800  index (bits 0-1) / status: bit 5 response ready, bit 6 data ready, bit 7 busy
 *   1F801801  index 0 W: command;            R: response FIFO
 *   1F801802  index 0 W: parameter FIFO;     index 1 W: interrupt enable;  R: data FIFO
 *   1F801803  index 0 W: request (bit 7: want data);  index 1 R/W: interrupt flags (W 1 = ack)
 *   volume:   index 2 1802/1803 = L->L, L->R;  index 3 1801/1802 = R->R, R->L;  index 3 1803 bit 5 = apply
 * Sector data goes to RAM over DMA channel 3.
 */
#include "cd.h"

typedef unsigned char u8;
typedef unsigned long u32;
typedef unsigned short u16;

#define CD_STAT (*(volatile u8 *)0x1F801800)
#define CD_REG1 (*(volatile u8 *)0x1F801801)
#define CD_REG2 (*(volatile u8 *)0x1F801802)
#define CD_REG3 (*(volatile u8 *)0x1F801803)
#define D3_MADR (*(volatile u32 *)0x1F8010B0)
#define D3_BCR  (*(volatile u32 *)0x1F8010B4)
#define D3_CHCR (*(volatile u32 *)0x1F8010B8)
#define DPCR    (*(volatile u32 *)0x1F8010F0)
#define SPU_MVOL_L (*(volatile u16 *)0x1F801D80)
#define SPU_MVOL_R (*(volatile u16 *)0x1F801D82)
#define SPU_CDVOL_L (*(volatile u16 *)0x1F801DB0)
#define SPU_CDVOL_R (*(volatile u16 *)0x1F801DB2)
#define SPU_CNT (*(volatile u16 *)0x1F801DAA)

#define C_GETSTAT 0x01
#define C_SETLOC  0x02
#define C_READN   0x06
#define C_PAUSE   0x09
#define C_SETFILTER 0x0D
#define C_SETMODE 0x0E
#define C_READS   0x1B

int cd_errors;
static u8 resp[16];
static int resp_n;

static int irq_flags(void)
{
    CD_STAT = 1;
    return CD_REG3 & 7;
}

static void take_response(void)
{
    resp_n = 0;
    while (CD_STAT & 0x20) {
        u8 b = CD_REG1;
        if (resp_n < 16)
            resp[resp_n] = b;
        resp_n++;
    }
}

static void ack(void)
{
    CD_STAT = 1;
    CD_REG3 = 0x1F;
}

static int wait_irq(void)
{
    long t;
    int f;

    for (t = 0; t < 4000000; t++)
        if ((f = irq_flags()) != 0) {
            take_response();
            ack();
            return f;
        }
    return 0;
}

/* read the sector waiting in the controller into dst (call after an INT1 was acknowledged) */
static void read_sector(void *dst)
{
    long t;

    CD_STAT = 0;
    CD_REG3 = 0x80;                     /* want data */
    for (t = 0; t < 100000 && !(CD_STAT & 0x40); t++)
        ;
    /* the bus timing the kernel sets before every CD DMA (a reset leaves 0x20843 and 0x31125): without
       the recovery period a real drive's data FIFO drops or repeats bytes (see mon/discboot.c) */
    *(volatile u32 *)0x1F801018 = 0x00020943;  /* CD-ROM delay */
    *(volatile u32 *)0x1F801020 = 0x0000132C;  /* COM_DELAY */
    DPCR |= 0x00008000;                 /* DMA channel 3 on */
    D3_MADR = (u32)dst;
    D3_BCR = (1 << 16) | 512;
    D3_CHCR = 0x11000000;               /* to RAM, start, trigger */
    while (D3_CHCR & 0x01000000)
        ;
    CD_STAT = 0;
    CD_REG3 = 0x00;
}

/* send a command; returns the first interrupt type (3 = acknowledged, 5 = error) */
static int cmd(int c, u8 *p, int np)
{
    int i, f;

    while (CD_STAT & 0x80)
        ;
    CD_STAT = 1;
    CD_REG3 = 0x5F;                     /* ack everything, reset the parameter FIFO */
    CD_STAT = 1;
    CD_REG2 = 0x1F;                     /* interrupts enabled (they still stop at I_MASK) */
    CD_STAT = 0;
    for (i = 0; i < np; i++)
        CD_REG2 = p[i];
    CD_REG1 = c;
    while ((f = wait_irq()) == 1)       /* a stray data-ready from an earlier read */
        ;
    return f;
}

static int bcd(int n)
{
    return (n / 10) << 4 | (n % 10);
}

static int setloc(int lba)
{
    u8 p[3];
    lba += 150;
    p[0] = bcd(lba / 4500);
    p[1] = bcd(lba / 75 % 60);
    p[2] = bcd(lba % 75);
    return cmd(C_SETLOC, p, 3);
}

static int pause(void)
{
    int f, n;

    f = cmd(C_PAUSE, 0, 0);
    for (n = 0; n < 64 && f != 2 && f != 0; n++) {      /* INT1s may still arrive before INT2 */
        f = wait_irq();
    }
    return f;
}

/*
 * A program started over the board after a reset finds the drive starting again: spinning up and
 * checking the disc, which takes seconds, with no BIOS boot to wait for it. As mon/discboot.c does:
 * GetStat twice (the lid latch), Init, then GetID until the drive decides (INT2 licensed; INT5 with
 * the disc-missing bit clear is a disc that failed the check, which a modchip's console still reads).
 */
int cd_init(void)
{
    int tries, f;
    long d;

    cmd(C_GETSTAT, 0, 0);
    cmd(C_GETSTAT, 0, 0);
    if (cmd(0x0A, 0, 0) == 3)           /* Init: INT3, then INT2 once done */
        wait_irq();
    for (tries = 0; tries < 400; tries++) {     /* ~50 ms each: up to 20 s */
        if (cmd(0x1A, 0, 0) == 3) {     /* GetID */
            f = wait_irq();
            if (f == 2)
                return 0;
            if (f == 5 && resp_n >= 8)
                return resp[1] & 0x40 ? -1 : 0;
        }
        for (d = 0; d < 1000000; d++)
            ;
    }
    return -1;
}

int cd_read(int lba, int n, void *buf)
{
    u8 mode = 0x80;                     /* 2x, 2048-byte sectors */
    u8 *dst = (u8 *)buf;
    int f, got = 0;

    if (cmd(C_SETMODE, &mode, 1) != 3 || setloc(lba) != 3)
        return -1;
    if (cmd(C_READN, 0, 0) != 3)
        return -1;
    while (got < n) {
        f = wait_irq();
        if (f == 1) {
            read_sector(dst);
            dst += 2048;
            got++;
        } else if (f == 5 || f == 0) {
            pause();
            return -1;
        }
    }
    pause();
    return 0;
}

static int name_eq(u8 *a, int n, char *b)
{
    int i;
    for (i = 0; i < n; i++)
        if (!b[i] || a[i] != (u8)b[i])
            return 0;
    return b[n] == 0;
}

static u32 le32(u8 *p)
{
    return p[0] | p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

int cd_find(char *name, int *lba, int *size)
{
    static u32 sec[512];
    u8 *s = (u8 *)sec, *r;
    int root, rsize, k, off;

    if (cd_read(16, 1, sec) || s[1] != 'C')
        return -1;
    root = le32(s + 156 + 2);
    rsize = le32(s + 156 + 10);
    for (k = 0; k * 2048 < rsize; k++) {
        if (cd_read(root + k, 1, sec))
            return -1;
        for (off = 0; off < 2048 && s[off]; off += s[off]) {
            r = s + off;
            if (name_eq(r + 33, r[32], name)) {
                *lba = le32(r + 2);
                *size = le32(r + 10);
                return 0;
            }
        }
    }
    return -1;
}

void cd_audio_on(void)
{
    SPU_MVOL_L = 0x3FFF;
    SPU_MVOL_R = 0x3FFF;
    SPU_CDVOL_L = 0x7FFF;
    SPU_CDVOL_R = 0x7FFF;
    SPU_CNT = SPU_CNT | 0xC001;         /* SPU on, unmuted, CD audio in */
    CD_STAT = 2;
    CD_REG2 = 0x80;                     /* L -> L */
    CD_REG3 = 0x00;                     /* L -> R */
    CD_STAT = 3;
    CD_REG1 = 0x80;                     /* R -> R */
    CD_REG2 = 0x00;                     /* R -> L */
    CD_REG3 = 0x20;                     /* apply, ADPCM unmuted */
}

int cd_stream_start(int lba)
{
    u8 mode = 0xC8;                     /* 2x, XA ADPCM, XA filter */
    static u8 filt[2] = { 1, 0 };

    cd_errors = 0;
    if (cmd(C_SETMODE, &mode, 1) != 3 || cmd(C_SETFILTER, filt, 2) != 3 || setloc(lba) != 3)
        return -1;
    return cmd(C_READS, 0, 0) == 3 ? 0 : -1;
}

int cd_stream_poll(void *dst)
{
    int f = irq_flags();

    if (!f)
        return 0;
    take_response();
    ack();
    if (f == 1) {
        read_sector(dst);
        return 1;
    }
    if (f == 5)
        cd_errors++;
    return 0;
}

void cd_stream_stop(void)
{
    u8 mode = 0x80;

    pause();
    cmd(C_SETMODE, &mode, 1);
}

/* raw access for diagnostics: the first response of a command, then any later interrupt */
static void copy_resp(u8 *r, int *nr)
{
    int i;
    if (nr)
        *nr = resp_n > 16 ? 16 : resp_n;
    if (r)
        for (i = 0; i < resp_n && i < 16; i++)
            r[i] = resp[i];
}

int cd_command(int c, u8 *p, int np, u8 *r, int *nr)
{
    int f = cmd(c, p, np);
    copy_resp(r, nr);
    return f;
}

int cd_next(u8 *r, int *nr)
{
    int f = wait_irq();
    copy_resp(r, nr);
    return f;
}

int cd_seek(int lba)
{
    int f;
    if (setloc(lba) != 3 || cmd(0x15, 0, 0) != 3)       /* SeekL */
        return -1;
    f = wait_irq();
    return f == 2 ? 0 : -1;
}
