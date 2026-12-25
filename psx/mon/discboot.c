/*
 * Disc boot without the shell's licence decision (docs/monitor.md "Disc boot").
 *
 * The shell refuses a disc whose GetID reports it unlicensed. The CD controller itself will still read it
 * once the host has walked the unlock commands $50-$56: unlock_flags bit 7 makes ReadN and ReadS skip the
 * failed region check. GetID ignores that bit, so the shell's decision cannot be fixed from outside; this
 * replaces it. It runs from the monitor at the takeover (kernel up, shell never started) and does what
 * boot_system does after the shell returns: SYSTEM.CNF, SetConf, load the EXE, start it.
 *
 * Controller behaviour this relies on, from the CD firmware disassembly (psx-cd-decomp, sc430930):
 *   - GetID is refused (INT5 first reply) until the drive has reached its region verdict; after that its
 *     second reply is INT2 (licensed) or INT5 (not).
 *   - every $50-$57 command replies INT5, success or failure: the only proof of an unlock is that ReadN
 *     starts working. A wrong fragment clears the ratchet, so the three regional variants can just be
 *     tried in turn.
 *   - only Reset ($1C), a decoder reset or power-on clears the unlock. Init ($0A) does not.
 *
 * It is too big for the monitor's kernel gap, so it is a separate blob (discboot.bin, linked at
 * DISCBOOT_BASE behind discboot_entry.s) that the host streams with MON_DISCBOOT and the monitor calls.
 * Polled throughout: interrupts are still off while the monitor idles. Sectors go through one buffer just
 * above the loader; the boot EXE must end below the loader, which it overwrites otherwise. Root directory
 * only, as on mkdisc.py's discs.
 */
#include "mon.h"

/*
 * DISCBOOT_LOG (build/psx/discboot_log.bin): every CD command and reply, GetID's verdict, each unlock
 * attempt and each sector read go to the board's EVENT register (W 0x0F10) as one word each,
 * kind << 24 | three bytes; PSX.discboot_log() in tools/psxpipe/host.py turns them back into text.
 */
#ifdef DISCBOOT_LOG
#define LOG(k, a, b, c) (*(volatile unsigned long *)0xBF000F10 = \
    (unsigned long)(k) << 24 | ((a) & 0xFF) << 16 | ((b) & 0xFF) << 8 | ((c) & 0xFF))
#else
#define LOG(k, a, b, c) ((void)0)
#endif

typedef unsigned char u8;
typedef unsigned long u32;

#define CD_STAT (*(volatile u8 *)0x1F801800)
#define CD_REG1 (*(volatile u8 *)0x1F801801)
#define CD_REG2 (*(volatile u8 *)0x1F801802)
#define CD_REG3 (*(volatile u8 *)0x1F801803)
#define D3_MADR (*(volatile u32 *)0x1F8010B0)
#define D3_BCR  (*(volatile u32 *)0x1F8010B4)
#define D3_CHCR (*(volatile u32 *)0x1F8010B8)
#define DPCR    (*(volatile u32 *)0x1F8010F0)
#define I_STAT  (*(volatile u32 *)0x1F801070)

#define SECT    ((u8 *)0x801FD000)      /* one 2 KB sector, after the loader, below the stack top 0x801FFF00 */
#define RAW     ((u8 *)0x801FD800)      /* one whole sector as the drive sends it: header, subheader, 2048 data (0x924 bytes) */

extern void SetConf(u32 evcb, u32 tcb, u32 stack);

static u8 resp[8];
static int resp_n;
static u32 root_lba, root_size;
static u8 boot_name[32];

/* ---------------------------------------------------------------------------------- controller */

/* The next interrupt (1-5) with its response, acknowledged; 0 after about two seconds. */
static int wait_irq(void)
{
    long t;
    int f;
    u8 b;

    for (t = 0; t < 4000000; t++) {
        CD_STAT = 1;
        if ((f = CD_REG3 & 7) != 0) {
            resp_n = 0;
            while (CD_STAT & 0x20) {
                b = CD_REG1;
                if (resp_n < 8)
                    resp[resp_n] = b;
                resp_n++;
            }
            CD_REG3 = 0x1F;
            return f;
        }
    }
    return 0;
}

/* Send a command; the first reply's interrupt (3 acknowledged, 5 error, 0 timeout). */
static int cmd(int c, u8 *p, int np)
{
    int f;

    while (CD_STAT & 0x80)
        ;
    CD_STAT = 1;
    CD_REG3 = 0x5F;                     /* acknowledge everything, clear the parameter FIFO */
    CD_REG2 = 0x1F;                     /* raise all interrupt types (I_MASK keeps them off the CPU) */
    CD_STAT = 0;
    while (np-- > 0)
        CD_REG2 = *p++;
    CD_REG1 = c;
    while ((f = wait_irq()) == 1)       /* a data-ready left over from a read */
        ;
    LOG(0xC0, c, f << 4 | (resp_n & 0xF), resp[0]);
    LOG(0xC1, resp[1], resp[2], resp[3]);
    return f;
}

static int bcd(u32 n)
{
    return (n / 10) << 4 | (n % 10);
}

/*
 * Read n sectors to dst (word aligned) with ReadN; 0 on success. The mode asks for whole sectors (0x924
 * bytes from the header on) so that each one's address can be checked: after a Pause a real drive still
 * holds a sector or two from the last read, and the next ReadN's first INT1 can hand one of those over
 * (Redux never does). Sectors that are not the one expected next are drained and dropped.
 */
static int read_once(u32 lba, u32 n, u8 *dst)
{
    u8 p[3];
    int f, wait, stale = 0;
    u32 *s, *d, k;

    lba += 150;
    p[0] = bcd(lba / 4500);
    p[1] = bcd(lba / 75 % 60);
    p[2] = bcd(lba % 75);
    LOG(0xA0, p[0], p[1], p[2]);
    if (cmd(0x02, p, 3) != 3 || cmd(0x06, 0, 0) != 3)  /* Setloc, ReadN */
        return -1;
    while (n != 0 && stale < 16) {
        /* wait_irq() gives up after well under a second on hardware, and the first sector can take longer:
           the drive seeks, and may still be spinning up to double speed. Allow ~5 s for it. */
        for (wait = 0; (f = wait_irq()) == 0 && wait < 10; wait++)
            ;
        if (f != 1) {
            LOG(0xA1, f, resp[0], resp[1]);
            break;
        }
        CD_STAT = 0;
        CD_REG3 = 0x80;                 /* want data */
        while (!(CD_STAT & 0x40))
            ;
        /* the bus timing the kernel sets before every CD DMA (boot leaves 0x20843 and 0x31125): without
           the recovery period a real drive's data FIFO drops or repeats bytes; Redux does not model it */
        *(volatile u32 *)0x1F801018 = 0x00020943;  /* CD-ROM delay */
        *(volatile u32 *)0x1F801020 = 0x0000132C;  /* COM_DELAY */
        DPCR |= 0x00008000;             /* DMA 3 on */
        D3_MADR = (u32)RAW;
        D3_BCR = (1 << 16) | (0x924 / 4);
        D3_CHCR = 0x11000000;
        while (D3_CHCR & 0x01000000)
            ;
        CD_REG3 = 0x00;
        if (RAW[0] != p[0] || RAW[1] != p[1] || RAW[2] != p[2]) {
            LOG(0xA2, RAW[0], RAW[1], RAW[2]);
            stale++;
            continue;
        }
        s = (u32 *)(RAW + 12);
        d = (u32 *)dst;
        for (k = 0; k < 512; k++)
            d[k] = s[k];
        dst += 2048;
        n--;
        lba++;
        p[0] = bcd(lba / 4500);
        p[1] = bcd(lba / 75 % 60);
        p[2] = bcd(lba % 75);
    }
    f = cmd(0x09, 0, 0);                /* Pause: INT3, then INT2 after any INT1s still queued */
    while (f != 2 && f != 0)
        f = wait_irq();
    LOG(0xA3, n >> 8, n, stale);
    return n == 0 ? 0 : -1;
}

/* A real drive now and then answers the first ReadN after a spin-up with INT2 and no data: try again. */
static int read_sectors(u32 lba, u32 n, u8 *dst)
{
    int t;

    for (t = 0; t < 3; t++)
        if (read_once(lba, n, dst) == 0)
            return 0;
    return -1;
}

/*
 * Clear the drive's "shell open" latch (stat bit 4): it is set when the lid opens and stays set until a
 * GetStat after the lid has closed, and until then GetID and ReadN are refused. The BIOS sends GetStat at
 * boot; after a disc swap under the monitor nobody had (Redux never sets the latch). 0 once it is clear,
 * -1 if the lid really is open.
 */
static int lid_closed(void)
{
    int tries;
    long d;

    for (tries = 0; tries < 10; tries++) {
        if (cmd(0x01, 0, 0) == 3 && !(resp[0] & 0x10))
            return 0;
        for (d = 0; d < 200000; d++)
            ;
    }
    return -1;
}

/* Wait for the region verdict: 2 licensed, 5 not, 0 no disc or never decided. */
static int getid(void)
{
    int tries, f;
    long d;

    for (tries = 0; tries < 400; tries++) {         /* ~50 ms each on hardware: the drive restarts its spin-up and region check on every console reset, and takes seconds */
        if (cmd(0x1A, 0, 0) == 3) {
            f = wait_irq();
            LOG(0xD0, f, resp_n, resp[0]);
            LOG(0xD1, resp[1], resp[2], resp[3]);
            LOG(0xD2, resp[4], resp[5], resp[6]);
            LOG(0xD3, resp[7], 0, 0);
            if (f == 2)
                return 2;
            if (f == 5 && resp_n >= 8)
                return resp[1] & 0x40 ? 0 : 5;  /* missing disc, or a disc that failed the check */
        } else if (resp[0] & 0x10) {
            lid_closed();                       /* the latch came back (lid opened again): clear it */
        }
        for (d = 0; d < 1000000; d++)   /* not decided yet: the drive is still spinning up or reading */
            ;
    }
    return 0;
}

static int len(char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

/* Walk $50-$56 with one regional fifth fragment. Every reply is INT5; only ReadN can tell. */
static void unlock(char *area)
{
    static char *frag[4] = { "Licensed by", "Sony", "Computer", "Entertainment" };
    int i;

    cmd(0x50, 0, 0);
    for (i = 0; i < 4; i++)
        cmd(0x51 + i, (u8 *)frag[i], len(frag[i]));
    cmd(0x55, (u8 *)area, len(area));
    cmd(0x56, 0, 0);
}

/* ---------------------------------------------------------------------------------- disc */

static u32 le32(u8 *p)
{
    return p[0] | p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/* ISO name (with ";1") against a SYSTEM.CNF name ending at any byte <= ' ', case folded. */
static int name_eq(u8 *iso, int n, u8 *s)
{
    int i, c;

    for (i = 0; i < n; i++, s++) {
        c = *s;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (c <= ' ')
            return iso[i] == ';';       /* "PSX.EXE" matches "PSX.EXE;1" */
        if (iso[i] != c)
            return 0;
    }
    return *s <= ' ';
}

static int find(u8 *name, u32 *lba, u32 *size)
{
    u32 k, off;
    u8 *r;

    for (k = 0; k * 2048 < root_size; k++) {
        if (read_sectors(root_lba + k, 1, SECT))
            return -1;
        for (off = 0; off < 2048 && SECT[off]; off += SECT[off]) {
            r = SECT + off;
            if (name_eq(r + 33, r[32], name)) {
                *lba = le32(r + 2);
                *size = le32(r + 10);
                return 0;
            }
        }
    }
    return -1;
}

/* SYSTEM.CNF: the value after "KEY =" at the start of a line, or 0. */
static u8 *cnf_value(char *key)
{
    u8 *p = SECT;
    int i;

    while (*p) {
        for (i = 0; key[i] && p[i] == (u8)key[i]; i++)
            ;
        if (!key[i]) {
            for (p += i; *p == ' ' || *p == '\t'; p++)
                ;
            if (*p == '=') {
                for (p++; *p == ' ' || *p == '\t'; p++)
                    ;
                return p;
            }
        }
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    return 0;
}

static u32 hex(u8 *p, u32 dflt)
{
    u32 v = 0;
    int c, any = 0;

    for (; p; p++, any = 1) {
        c = *p | 0x20;
        if (c >= '0' && c <= '9')
            c -= '0';
        else if (c >= 'a' && c <= 'f')
            c -= 'a' - 10;
        else
            break;
        v = v << 4 | c;
    }
    return any ? v : dflt;
}

/*
 * Unlock, read SYSTEM.CNF, SetConf, load the boot EXE. On success fills pc/sp/gp and returns 0, ready for
 * the caller to start it; otherwise a MON_E_ code.
 */
static long boot_disc(u32 *pc, u32 *sp, u32 *gp)
{
    static char *area[3] = { "of America", "(Europe)", "Inc." };
    u8 mode = 0xA0;                     /* double speed, whole sectors (read_sectors checks each header) */
    u32 lba, size, tcb, evcb, stack, taddr, tsize, baddr, bsize, *h;
    u8 *p, *q;
    int i;

    if (lid_closed())
        return MON_E_DISC;
    cmd(0x0A, 0, 0);                    /* Init: INT3, then INT2 */
    wait_irq();
    i = getid();
    if (i == 0)
        return MON_E_DISC;
    /* Setmode only now: Init sets mode 20h (whole sectors) when it completes, which on a real
       drive is after the spin-up, seconds after its INT3. A Setmode sent before that is undone,
       and ReadN then delivers each sector from its header on. GetID's verdict comes after it. */
    if (cmd(0x0E, &mode, 1) != 3)
        return MON_E_DISC;
    if (i == 5) {                       /* the shell would stop here */
        for (i = 0; i < 3; i++) {
            LOG(0xF0, i, 0, 0);
            unlock(area[i]);
            if (read_sectors(16, 1, SECT) == 0)
                break;
        }
        if (i == 3)
            return MON_E_LOCKED;
    }

    if (read_sectors(16, 1, SECT) || SECT[1] != 'C')    /* the primary volume descriptor, "CD001" */
        return MON_E_DISC;
    root_lba = le32(SECT + 156 + 2);
    root_size = le32(SECT + 156 + 10);

    /* boot_system's defaults, then SYSTEM.CNF over them */
    tcb = 4;
    evcb = 16;
    stack = 0x801FFF00;
    p = (u8 *)"PSX.EXE;1";
    if (find((u8 *)"SYSTEM.CNF;1", &lba, &size) == 0) {
        if (read_sectors(lba, 1, SECT))
            return MON_E_DISC;
        SECT[size < 2048 ? size : 2047] = 0;
        tcb = hex(cnf_value("TCB"), tcb);
        evcb = hex(cnf_value("EVENT"), evcb);
        stack = hex(cnf_value("STACK"), stack);
        if ((q = cnf_value("BOOT")) != 0) {     /* "cdrom:\NAME.EXE;1": root directory only */
            for (p = q; *p > ' ' && *p != ':'; p++)
                ;
            p = *p == ':' ? p + 1 : q;
            while (*p == '\\')
                p++;
            for (i = 0; i < 31 && p[i] > ' '; i++)
                boot_name[i] = p[i];
            boot_name[i] = 0;
            p = boot_name;
        }
    }
    SetConf(evcb, tcb, stack);

    if (find(p, &lba, &size))
        return MON_E_NOFILE;
    if (read_sectors(lba, 1, SECT))
        return MON_E_DISC;
    h = (u32 *)SECT;
    if (h[0] != 0x582D5350 || h[1] != 0x45584520)       /* "PS-X EXE" */
        return MON_E_FORMAT;
    *pc = h[4];
    *gp = h[5];
    taddr = h[6];
    tsize = (h[7] + 2047) & ~2047;      /* whole sectors: up to 2 KB past the text, into bss or free RAM */
    baddr = h[10];
    bsize = h[11];
    if ((taddr & 3) || taddr < 0x80010000 || taddr + tsize > DISCBOOT_BASE)
        return MON_E_FORMAT;
    if (bsize && ((baddr & 3) || baddr < 0x80010000 || baddr + bsize > DISCBOOT_BASE))
        return MON_E_FORMAT;            /* zeroing it would wipe this loader mid-run */
    if (read_sectors(lba + 1, tsize >> 11, (u8 *)taddr))
        return MON_E_DISC;
    for (; bsize >= 4; bsize -= 4, baddr += 4)
        *(u32 *)baddr = 0;

    CD_STAT = 1;
    CD_REG3 = 0x1F;                     /* leave no CD interrupt pending for the program's CdInit */
    I_STAT = ~4;
    *sp = stack;                        /* boot_system: s_addr = STACK, s_size = 0 */
    return 0;
}

long discboot(u32 *pc, u32 *sp, u32 *gp)
{
    long r = boot_disc(pc, sp, gp);

    LOG(0xEE, r >> 16, r >> 8, r);
    return r;
}
