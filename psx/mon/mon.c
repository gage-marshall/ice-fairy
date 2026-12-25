/*
 * The resident monitor. Lives in the kernel gap 0x8000C160..0x8000DFFF (docs/firmware.md 3.3).
 *
 * After the takeover it hooks:
 *   - B(3Dh)/A(3Ch) putchar: console output goes to the pipe's TTY register (BIOS printf included)
 *   - the general exception vector 0x80000080: every interrupt lets the monitor service the pipe while a
 *     program runs; every crash or break instruction stops the program and reports its registers
 * then idles, waiting for the host. Messages are the 0x04xx family of docs/monitor.md.
 */
#include "pipe.h"
#include "mon.h"

extern void mon_jump(unsigned long pc, unsigned long sp, unsigned long gp);
extern void FlushCache(void);
extern void mon_enable_irqs(void);
extern void cop0_set_bpc(unsigned long);
extern void cop0_set_bpcm(unsigned long);
extern void cop0_set_dcic(unsigned long);
extern void mon_vector_general(void);
extern unsigned long mon_booted;
extern char _fbss[], end[];
extern void scr_init(void);              /* screen.c: the status lines on the TV */
extern void scr_line(int row, char *s);

#define I_STAT   (*(volatile unsigned long *)0xBF801070)
#define I_MASK   (*(volatile unsigned long *)0xBF801074)
#define GP0      (*(volatile unsigned long *)0xBF801810)
#define GPUREAD  (*(volatile unsigned long *)0xBF801810)
#define GPUSTAT  (*(volatile unsigned long *)0xBF801814)
#define D2_CHCR  (*(volatile unsigned long *)0xBF8010A8)
#define A_TABLE  ((volatile unsigned long *)0xA0000200)
#define B_TABLE  ((volatile unsigned long *)0xA0000874)
#define VEC_GENERAL ((volatile unsigned long *)0xA0000080)

unsigned long mon_kernel_stub[4];       /* the kernel's exception stub, chained to */

static unsigned long tx_count;          /* STREAM + TTY bytes sent (protocol tx_count) */
static unsigned long tx_limit;          /* last tx_limit seen */
static unsigned long rx_tail;
static unsigned long halted;
static unsigned long *cur_frame;        /* frame of the interrupted/stopped program (exception context) */
static unsigned long stop_tag;          /* tag of the HALT request the next STOP answers */
static unsigned long in_service;        /* the idle loop is mid-message: interrupts must not interleave */

/* ---------------------------------------------------------------------------------- pipe I/O */

static unsigned long st(unsigned long off)
{
    unsigned long a, b;

    do {
        a = PIPE_U32(PIPE_STATUS + off);
        b = PIPE_U32(PIPE_STATUS + off);
    } while (a != b);
    return a;
}

static void credit(unsigned long n)
{
    while ((long)(tx_limit - tx_count) < (long)n)
        tx_limit = st(ST_TX_LIMIT);
}

static void tx_word(unsigned long w)
{
    credit(4);
    PIPE_U32(PIPE_W_STREAM) = w;
    tx_count += 4;
}

/* message header: u16 type, u16 tag, u32 len */
static void tx_header(unsigned long type, unsigned long tag, unsigned long len)
{
    tx_word(type | (tag << 16));
    tx_word(len);
}

static void tx_bytes(unsigned char *p, unsigned long n)
{
    unsigned long w, i;

    if (((unsigned long)p & 3) == 0) {
        for (; n >= 4; n -= 4, p += 4)
            tx_word(*(unsigned long *)p);
    }
    while (n != 0) {
        w = 0;
        for (i = 0; i < 4; i++) {
            if (n != 0) {
                w |= (unsigned long)*p++ << (8 * i);
                n--;
            }
        }
        tx_word(w);
    }
}

static void tx_ack(unsigned long tag, unsigned long status)
{
    tx_header(MON_ACK, tag, 4);
    tx_word(status);
}

int mon_putchar(int c)
{
    if (c == '\r')
        return c;
    credit(1);
    PIPE_U8(PIPE_W_TTY) = c;
    tx_count++;
    return c;
}

static void puts_tty(char *s)
{
    while (*s)
        mon_putchar(*s++);
}

static unsigned long rx_u8(unsigned long off)
{
    return PIPE_U8(PIPE_RING + ((rx_tail + off) & (PIPE_RING_SIZE - 1)));
}

static unsigned long rx_u32(unsigned long off)
{
    return rx_u8(off) | (rx_u8(off + 1) << 8) | (rx_u8(off + 2) << 16) | (rx_u8(off + 3) << 24);
}

/* Map a page; the host stages pages as it sees requests, so keep asking (~10 s at most). */
static int map_page(unsigned long id)
{
    long tries, n;

    for (tries = 0; tries < 500; tries++) {
        PIPE_U32(PIPE_W_PAGE) = id;
        for (n = 0; n < 4000; n++)
            if (st(ST_PAGE_MAPPED) == id)
                return 1;
    }
    return 0;
}

/* Copy n bytes of the page stream starting at byte `pos` (page `first` holds bytes 0..4095) to dst. */
static int stream_copy(unsigned long first, unsigned long pos, unsigned char *dst, unsigned long n)
{
    unsigned long page, off, k;

    while (n != 0) {
        page = first + (pos >> 12);
        off = pos & (PIPE_PAGE_SIZE - 1);
        if (!map_page(page))
            return 0;
        k = PIPE_PAGE_SIZE - off;
        if (k > n)
            k = n;
        pos += k;
        n -= k;
        if ((((unsigned long)dst | off | k) & 3) == 0) {
            for (; k != 0; k -= 4, off += 4, dst += 4)
                *(unsigned long *)dst = PIPE_U32(PIPE_APERTURE + off);
        } else {
            for (; k != 0; k--)
                *dst++ = PIPE_U8(PIPE_APERTURE + off++);
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------------------- commands */

static void send_stop(unsigned long tag, unsigned long reason, unsigned long *frame)
{
    tx_header(MON_STOP, tag, 4 + 38 * 4);
    tx_word(reason);
    tx_bytes((unsigned char *)frame, 38 * 4);
}

static void cmd_vram(unsigned long tag, unsigned long xy, unsigned long wh)
{
    unsigned long words, n;

    words = ((wh & 0xFFFF) * (wh >> 16) + 1) >> 1;
    while (D2_CHCR & 0x01000000)        /* a program's list DMA still running: GPUSTAT reads "ready" */
        ;                               /* between its primitives, and our words would land mid-list */
    while (!(GPUSTAT & 0x04000000))     /* ready for a command */
        ;
    GP0 = 0x01000000;                   /* clear the texture cache */
    GP0 = 0xC0000000;                   /* VRAM -> CPU */
    GP0 = xy;
    GP0 = wh;
    while (!(GPUSTAT & 0x08000000))     /* ready to send VRAM */
        ;
    tx_header(MON_DATA, tag, words * 4);
    for (n = 0; n < words; n++)
        tx_word(GPUREAD);
}

/* Start a loaded program: announce it, then hand over with interrupts on. */
static void start_program(unsigned long pc, unsigned long sp, unsigned long gp)
{
    FlushCache();
    tx_header(MON_EXEC, 0, 4);
    tx_word(pc);
    mon_enable_irqs();
    mon_jump(pc, sp, gp);
}

/* PS-X EXE in a page stream: header (2 KB), then t_size bytes of text for t_addr. */
static long cmd_exec(unsigned long first)
{
    unsigned long h[16], pc, gp, taddr, tsize, baddr, bsize, saddr, ssize;

    if (!stream_copy(first, 0, (unsigned char *)h, sizeof(h)))
        return MON_E_PAGE;
    if (h[0] != 0x582D5350 || h[1] != 0x45584520)       /* "PS-X EXE" */
        return MON_E_FORMAT;
    scr_line(3, "LOADING PROGRAM");
    pc = h[4]; gp = h[5]; taddr = h[6]; tsize = h[7];
    baddr = h[10]; bsize = h[11]; saddr = h[12]; ssize = h[13];
    if (taddr < 0x80010000 || taddr + tsize > 0x80200000)
        return MON_E_FORMAT;
    if (!stream_copy(first, 0x800, (unsigned char *)taddr, tsize))
        return MON_E_PAGE;
    for (; bsize >= 4; bsize -= 4, baddr += 4)
        *(unsigned long *)baddr = 0;
    scr_line(3, "STARTING PROGRAM");
    start_program(pc, saddr ? saddr + ssize : 0x801FFF00, gp);
    return 0;                           /* not reached */
}

/*
 * Boot the disc in the drive past the shell's licence check. The loader (discboot.c) does not fit in the
 * kernel gap, so it arrives in a page stream with the request and runs from DISCBOOT_BASE.
 */
static long cmd_discboot(unsigned long first, unsigned long len)
{
    unsigned long pc, sp, gp;
    long r;

    if (len == 0 || len > 0x5000)
        return MON_E_FORMAT;
    scr_line(3, "BOOTING THE DISC");
    if (!stream_copy(first, 0, (unsigned char *)DISCBOOT_BASE, len))
        return MON_E_PAGE;
    FlushCache();
    if ((r = ((long (*)(unsigned long *, unsigned long *, unsigned long *))DISCBOOT_BASE)(&pc, &sp, &gp)) == 0)
        start_program(pc, sp, gp);
    return r;
}

static void service(void);

/* Stop here (exception context) until the host says continue. */
static void halt_loop(unsigned long *frame, unsigned long reason)
{
    cur_frame = frame;
    halted = 1;
    send_stop(stop_tag, reason, frame);
    stop_tag = 0;
    while (halted)
        service();
    cur_frame = 0;
}

/* Handle every complete message in the RX ring. */
static void service(void)
{
    unsigned long head, type, tag, len, a, b;
    long r;

    if (in_service)
        return;
    in_service = 1;
    head = st(ST_RX_HEAD);
    if (head - rx_tail > PIPE_RING_SIZE) {
        /* More queued than the ring holds: the board restarted (rx_head back to 0) while we kept running.
           Walking the gap would take ~2^32 empty messages, each an RX_TAIL write the board turns into a
           USB event: a flood that can keep it off USB. Drop it all and start over at the board's head. */
        rx_tail = head;
        PIPE_U32(PIPE_W_RX_TAIL) = rx_tail;
    }
    while (head - rx_tail >= 8) {
        type = rx_u32(0) & 0xFFFF;
        tag = rx_u32(0) >> 16;
        len = rx_u32(4);
        if (len > PIPE_RING_SIZE - 8) {     /* can never fit: garbage, so resync rather than wait forever */
            rx_tail = head;
            PIPE_U32(PIPE_W_RX_TAIL) = rx_tail;
            break;
        }
        if (head - rx_tail < 8 + len)
            break;
        a = len >= 4 ? rx_u32(8) : 0;
        b = len >= 8 ? rx_u32(12) : 0;
        switch (type) {
        case MON_PING:
            tx_ack(tag, a);
            break;
        case MON_PEEK:
            tx_header(MON_DATA, tag, b);
            tx_bytes((unsigned char *)a, b);
            break;
        case MON_POKE:
            for (r = 0; r < (long)len - 4; r++)
                ((unsigned char *)a)[r] = rx_u8(12 + r);
            tx_ack(tag, 0);
            break;
        case MON_POKE_PAGES:            /* a = dst, b = first page, len 12: u32 count */
            tx_ack(tag, stream_copy(b, 0, (unsigned char *)a, rx_u32(16)) ? 0 : MON_E_PAGE);
            break;
        case MON_EXEC:
        case MON_DISCBOOT:
            if (cur_frame) {
                tx_ack(tag, MON_E_BUSY);        /* a program owns the machine: reset first */
                break;
            }
            rx_tail += (8 + len + 3) & ~3;
            PIPE_U32(PIPE_W_RX_TAIL) = rx_tail;
            tx_ack(tag, 0);
            in_service = 0;                     /* the program's interrupts may service from here on */
            r = type == MON_EXEC ? cmd_exec(a) : cmd_discboot(a, b);    /* only return on error */
            in_service = 1;
            if (type == MON_EXEC)
                scr_line(3, "PROGRAM FAILED TO LOAD");
            else
                scr_line(3, "DISC BOOT FAILED");
            tx_ack(tag, r);
            continue;
        case MON_HALT:
            if (!cur_frame) {
                tx_ack(tag, MON_E_IDLE);
                break;
            }
            stop_tag = tag;                     /* halt_loop sends the STOP */
            halted = 1;
            break;
        case MON_CONT:
            halted = 0;
            tx_ack(tag, 0);
            break;
        case MON_REGS:
            if (cur_frame)
                send_stop(tag, MON_STOP_REGS, cur_frame);
            else
                tx_ack(tag, MON_E_IDLE);
            break;
        case MON_SETREG:
            if (cur_frame && a < 38)
                cur_frame[a] = b;
            tx_ack(tag, cur_frame ? 0 : MON_E_IDLE);
            break;
        case MON_VRAM:
            cmd_vram(tag, a, b);
            break;
        case MON_BREAK:                         /* a = address (0 clears): one-shot execute breakpoint */
            cop0_set_dcic(0);
            if (a) {
                cop0_set_bpc(a);
                cop0_set_bpcm(0xFFFFFFFF);
                cop0_set_dcic(0xE1800000);
            }
            tx_ack(tag, 0);
            break;
        default:
            tx_ack(tag, MON_E_UNKNOWN);
            break;
        }
        rx_tail += (8 + len + 3) & ~3;
        PIPE_U32(PIPE_W_RX_TAIL) = rx_tail;
    }
    in_service = 0;
}

/* ---------------------------------------------------------------------------------- exceptions */

/* Called from entry.s with the saved frame. Returns 0 to chain to the kernel, 1 to resume at EPC. */
long mon_exception(unsigned long *frame)
{
    unsigned long code = (frame[F_CAUSE] >> 2) & 31;

    if (frame[F_REASON] == 1) {                 /* COP0 hardware breakpoint: one-shot */
        cop0_set_dcic(0);
        halt_loop(frame, MON_STOP_HWBREAK);
        return 1;
    }
    if (code == 0) {                            /* interrupt: service the pipe, then the kernel's turn */
        if (I_STAT & 0x400) {
            I_STAT = ~0x400;
            PIPE_U32(PIPE_W_IRQ_CTRL) = 3;      /* acknowledge, stay enabled */
        }
        I_MASK |= 0x400;                        /* programs that reset I_MASK get it back */
        cur_frame = frame;
        service();
        if (halted)
            halt_loop(frame, MON_STOP_HALT);
        cur_frame = 0;
        return 0;
    }
    if (code == 8)                              /* syscall: the kernel's */
        return 0;
    if (code == 9) {                            /* break instruction */
        halt_loop(frame, MON_STOP_BREAK);
        frame[F_EPC] += 4;
        return 1;
    }
    halt_loop(frame, MON_STOP_CRASH);           /* anything else: the program crashed */
    return 1;
}

/* ---------------------------------------------------------------------------------- boot */

void mon_boot(void)
{
    char *p;
    int i;

    mon_booted = 1;
    for (p = _fbss; p < end; p++)
        *p = 0;

    for (i = 0; i < 4; i++)
        mon_kernel_stub[i] = VEC_GENERAL[i];
    VEC_GENERAL[0] = 0x08000000 | (((unsigned long)mon_vector_general >> 2) & 0x03FFFFFF);
    VEC_GENERAL[1] = 0;
    A_TABLE[0x3C] = (unsigned long)mon_putchar;
    B_TABLE[0x3D] = (unsigned long)mon_putchar;
    FlushCache();

    tx_limit = st(ST_TX_LIMIT);
    rx_tail = st(ST_RX_HEAD);                   /* anything queued before boot is stale */
    PIPE_U32(PIPE_W_RX_TAIL) = rx_tail;
    I_MASK |= 0x400;
    PIPE_U32(PIPE_W_IRQ_CTRL) = 1;

    tx_header(MON_HELLO, 0, 12);
    tx_word(MON_VERSION);
    tx_word(0x8000C160);
    tx_word((unsigned long)end);
    PIPE_U32(PIPE_W_EVENT) = EV_MON_UP;
    puts_tty("monitor: up\n");
    scr_init();
    scr_line(0, "PSX-PIO MONITOR");
    scr_line(1, "READY - WAITING FOR HOST");

    for (;;)
        service();
}
