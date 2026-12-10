/*
 * Console Report: what this machine actually is, probed from the hardware rather than taken from
 * the BIOS. Rows appear as each probe finishes. The SCEx section is first-class: the CD
 * controller's own counters (Test 19h,05h) at boot, plus a live sample (Test 19h,04h, dwell,
 * 05h) that triangle repeats: the readout for checking a burned disc's wobble.
 *
 * Sources: psx-spx "CDROM - Test Commands" for 19h,20h/21h/22h/23h-25h and 04h/05h and GetID;
 * the decompile for the ROM layout (version string 0xBFC7FF32, kernel date 0xBFC00100, kernel
 * ID 0xBFC0012C).
 */
#include "gpu.h"
#include "pad.h"
#include "cd.h"

extern int printf(char *fmt, ...);
extern void backdrop(void);

#define I_STAT  (*(volatile u32 *)0x1F801070)
#define T1_CNT  (*(volatile u32 *)0x1F801110)
#define T1_MODE (*(volatile u32 *)0x1F801114)
#define T2_CNT  (*(volatile u32 *)0x1F801120)
#define T2_MODE (*(volatile u32 *)0x1F801124)
#define GPUSTAT (*(volatile u32 *)0x1F801814)
#define WIN(o)  (*(volatile u32 *)(0x1F000000 + (o)))

/* ------------------------------------------------------------------------------- rows */
#define MAXR 48
typedef struct {
    char label[16];
    char value[48];
    char note[64];
    u8 kind;                            /* 0 row, 1 heading, 2 SCEx headline */
} ROW;
static ROW rows[MAXR];
static int nrows;

static char *scpy(char *d, char *s)
{
    while (*s)
        *d++ = *s++;
    *d = 0;
    return d;
}

static char *sint(char *d, long v)
{
    char t[12];
    int n = 0;

    if (v < 0) {
        *d++ = '-';
        v = -v;
    }
    do {
        t[n++] = '0' + v % 10;
        v /= 10;
    } while (v);
    while (n)
        *d++ = t[--n];
    *d = 0;
    return d;
}

static char *shex(char *d, int v)
{
    static char hx[] = "0123456789ABCDEF";
    *d++ = hx[(v >> 4) & 15];
    *d++ = hx[v & 15];
    *d = 0;
    return d;
}

static char *sbcd(char *d, int v)       /* a BCD byte as two digits ("A1" stays "A1") */
{
    return shex(d, v);
}

static ROW *add(char *label, char *value, char *note, int kind)
{
    ROW *r;

    if (nrows >= MAXR)
        return &rows[MAXR - 1];
    r = &rows[nrows++];
    scpy(r->label, label);
    scpy(r->value, value ? value : "");
    scpy(r->note, note ? note : "");
    r->kind = kind;
    return r;
}

static int seq(char *a, char *b, int n)
{
    while (n--)
        if (*a++ != *b++)
            return 0;
    return 1;
}

/* ----------------------------------------------------------------------------- probes */
static char bios_region, bios_major, board_bios;
static char board[24];
static char *series = "";

static void probe_software(void)
{
    char v[48], *p, *rom = (char *)0xBFC7FF32;
    u32 date = *(volatile u32 *)0xBFC00100;
    int i;

    add("Software", 0, 0, 1);
    if (seq(rom, "System ROM Version ", 19)) {
        for (i = 0; i < 40 && rom[19 + i] >= ' '; i++)
            v[i] = rom[19 + i];
        v[i] = 0;
        bios_region = i ? v[i - 1] : 0;
        bios_major = v[0];
        add("BIOS", v, bios_region == 'A' ? "Americas. Cirno has never been there."
                       : bios_region == 'E' ? "Europe. Very far from Gensokyo."
                       : bios_region == 'J' ? "Japan. Practically next door." : "A region Cirno cannot read.", 0);
    } else {
        bios_major = '1';
        add("BIOS", "1.0 (no version string)", "The very first one. Vintage.", 0);
    }
    p = scpy(v, "");
    p = shex(p, date >> 24);
    p = shex(p, date >> 16);
    *p++ = '-';
    p = shex(p, date >> 8);
    *p++ = '-';
    p = shex(p, date);
    p = scpy(p, "  ");
    for (i = 0; i < 20 && ((char *)0xBFC0012C)[i] >= ' ' && ((char *)0xBFC0012C)[i] != ' '; i++)
        *p++ = ((char *)0xBFC0012C)[i];
    *p = 0;
    add("Kernel", v, "Built before Cirno learned to count.", 0);
}

typedef struct {
    u8 yy, mm, dd, ver;
    char *board, *series;
    char bios;                          /* the BIOS major version this board shipped with ('?' any) */
} CDVER;

/* psx-spx's 19h,20h table (the last row's date is unverified) */
static CDVER cdvers[] = {
    { 0x94, 0x09, 0x19, 0xC0, "PU-7", "SCPH-1000", '1' },
    { 0x94, 0x11, 0x18, 0xC0, "PU-7", "SCPH-1000/1001/1002", '?' },
    { 0x94, 0x11, 0x28, 0x01, "DTL-H2000", "dev kit", '?' },
    { 0x95, 0x05, 0x16, 0xC1, "LATE-PU-8", "SCPH-1001/1002/3x00", '2' },
    { 0x95, 0x07, 0x24, 0xC1, "LATE-PU-8", "SCPH-1001/1002/3x00/5000", '?' },
    { 0x95, 0x07, 0x24, 0xD1, "LATE-PU-8 debug", "DTL-H", '?' },
    { 0x96, 0x08, 0x15, 0xC2, "PU-16", "SCPH-5903 (Video CD)", '?' },
    { 0x96, 0x08, 0x18, 0xC1, "LATE-PU-8", "Net Yaroze", '?' },
    { 0x96, 0x09, 0x12, 0xC2, "PU-18", "SCPH-5000 (Japan)", '3' },
    { 0x97, 0x01, 0x10, 0xC2, "PU-18", "SCPH-5001/5501/5502", '3' },
    { 0x97, 0x08, 0x14, 0xC2, "PU-20", "SCPH-7xxx", '4' },
    { 0x98, 0x06, 0x10, 0xC3, "PU-22", "SCPH-75xx/9xxx", '4' },
    { 0x99, 0x02, 0x01, 0xC3, "PU-23 / PM-41", "SCPH-9xxx / PS one", '4' },
    { 0xA1, 0x03, 0x06, 0xC3, "PM-41(2)", "PS one (late)", '4' },
};

static void chip_row(char *label, int sub)
{
    u8 p = sub, r[16];
    char v[20];
    int n, f, i;

    f = cd_command(0x19, &p, 1, r, &n);
    if (f != 3) {
        add(label, "n/a", "This controller does not say.", 0);
        return;
    }
    for (i = 0; i < n && i < 16; i++)
        v[i] = r[i] >= ' ' && r[i] < 0x7F ? r[i] : '?';
    v[i] = 0;
    add(label, v, 0, 0);
}

static void probe_cd(void)
{
    u8 p, r[16];
    char v[48], *q;
    int n, f, i;

    add("CD drive", 0, 0, 1);
    p = 0x20;
    f = cd_command(0x19, &p, 1, r, &n);
    if (f == 3 && n >= 4) {
        q = scpy(v, "");
        q = sbcd(q, r[0]);
        *q++ = '/';
        q = sbcd(q, r[1]);
        *q++ = '/';
        q = sbcd(q, r[2]);
        q = scpy(q, "  v");
        q = shex(q, r[3]);
        scpy(board, "unknown board");
        for (i = 0; i < (int)(sizeof cdvers / sizeof cdvers[0]); i++)
            if (cdvers[i].yy == r[0] && cdvers[i].mm == r[1] && cdvers[i].dd == r[2] && cdvers[i].ver == r[3]) {
                scpy(board, cdvers[i].board);
                series = cdvers[i].series;
                board_bios = cdvers[i].bios;
            }
        add("Controller", v, 0, 0);
        q = scpy(v, board);
        if (*series) {
            q = scpy(q, ": ");
            scpy(q, series);
        }
        add("Board", v, "Dated by the CD controller firmware.", 0);
    } else
        add("Controller", "no answer", "Shy drive.", 0);

    p = 0x22;
    f = cd_command(0x19, &p, 1, r, &n);
    for (i = 0; f == 3 && i < n && i < 15; i++)
        v[i] = r[i];
    v[f == 3 ? i : 0] = 0;
    add("Drive region", f == 3 ? v : "n/a (vC0)", "What the drive itself thinks it is.", 0);

    p = 0x21;
    f = cd_command(0x19, &p, 1, r, &n);
    q = scpy(v, f == 3 ? (r[0] & 2 ? "lid open" : "lid closed") : "n/a");
    if (f == 3)
        scpy(q, r[0] & 1 ? ", sled at POS0" : ", sled out");
    add("Switches", v, 0, 0);
    chip_row("Servo amp", 0x23);
    chip_row("DSP", 0x24);
    chip_row("Decoder", 0x25);
}

/* SCEx: the boot-time counters are only readable until the first 19h,04h, so keep them */
static int scex_boot_total = -1, scex_boot_ok = -1;
static int scex_live_total = -1, scex_live_ok = -1, scex_live_row = -1;
static char getid_region[5];
static int getid_flags = -1;

static void scex_interpret(void)
{
    ROW *r = &rows[scex_live_row];
    char *q;

    q = scpy(r->value, "");
    q = sint(q, scex_live_total);
    q = scpy(q, " read, ");
    q = sint(q, scex_live_ok);
    scpy(q, " valid in 1.5 s");
    if (scex_live_total == 0)
        scpy(r->note, "Nothing like SCEx under the head.");
    else if (scex_live_ok == 0)
        scpy(r->note, "\047S\047 only (stock drives do too).");
    else
        scpy(r->note, "Full SCEx decoded right now.");
}

static void probe_scex_boot(void)
{
    u8 p = 0x05, r[16], id[16];
    char v[48], *q;
    int n, f, i;

    add("SCEx", 0, 0, 1);
    if (scex_boot_total < 0) {
        f = cd_command(0x19, &p, 1, r, &n);
        if (f == 3 && n >= 2) {
            scex_boot_total = r[0];
            scex_boot_ok = r[1];
        }
    }
    q = scpy(v, "");
    if (scex_boot_total >= 0) {
        q = sint(q, scex_boot_ok);
        q = scpy(q, " of ");
        q = sint(q, scex_boot_total);
        scpy(q, " valid");
    } else
        scpy(v, "no answer");
    add("At boot", v, scex_boot_ok > 0 ? "Unlocked by the disc\047s wobble."
                      : scex_boot_total == 0 ? "No SCEx: something else let us in."
                      : "\047S\047 seen, no SCEx: garbled wobble.", 2);

    /* GetID: does the drive call this disc licensed, and for which region? */
    f = cd_command(0x1A, 0, 0, r, &n);
    if (f == 3)
        f = cd_next(id, &n);
    if ((f == 2 || f == 5) && n >= 8) {
        getid_flags = id[1];
        for (i = 0; i < 4; i++)
            getid_region[i] = id[4 + i] >= ' ' && id[4 + i] < 0x7F ? id[4 + i] : '.';
        getid_region[4] = 0;
    }
    q = scpy(v, "");
    if (getid_flags < 0)
        scpy(v, "no answer");
    else if (getid_flags & 0x40)
        scpy(v, "no disc");
    else if (getid_flags & 0x80) {
        q = scpy(q, getid_flags & 0x10 ? "audio CD" : "unlicensed");
    } else {
        q = scpy(q, "licensed, ");
        scpy(q, getid_region);
    }
    add("GetID", v, getid_flags >= 0 && !(getid_flags & 0xC0) ? "A Americas, E Europe, I Japan."
                    : "Unlicensed, still running. Nice.", 0);
    scex_live_row = nrows;
    add("Live", "measuring...", "Test 04h at the disc start, 1.5 s.", 2);
}

static void scex_live_start(void)
{
    u8 p = 0x04, r[16];
    int n;

    cd_seek(0);                         /* the head near the start of the program area */
    cd_command(0x19, &p, 1, r, &n);
    scpy(rows[scex_live_row].value, "measuring...");
}

static void scex_live_finish(void)
{
    u8 p = 0x05, r[16];
    int n;

    if (cd_command(0x19, &p, 1, r, &n) == 3 && n >= 2) {
        scex_live_total = r[0];
        scex_live_ok = r[1];
        scex_interpret();
    } else
        scpy(rows[scex_live_row].value, "no answer");
    printf("report: SCEx boot %d/%d, live %d/%d, GetID %s flags %d\n", scex_boot_ok, scex_boot_total,
           scex_live_ok, scex_live_total, getid_region, getid_flags);
}

static void probe_hardware(void)
{
    volatile u32 *a = (u32 *)0xA0180000, *b = (u32 *)0xA0380000;
    u32 save_a = *a, save_b = *b, ticks = 0, prev, now;
    char v[48], *q;
    int ram8, gv, lines, frames, hz;

    add("Hardware", 0, 0, 1);
    /* RAM: 2 MB retail units mirror it across the 8 MB window */
    *a = 0x9C1A0009;
    *b = 0;
    ram8 = *a == 0x9C1A0009;
    *a = 0x12345678;
    ram8 = ram8 && *b != 0x12345678;
    *a = save_a;
    *b = save_b;
    add("RAM", ram8 ? "8 MB" : "2 MB", ram8 ? "A dev unit? Cirno is impressed." : "Cirno can count that high.", 0);

    gv = gpu_version();
    q = scpy(v, gv ? "208-pin, version " : "160-pin (old)");
    if (gv)
        sint(q, gv);
    add("GPU", v, gv ? 0 : "The original GPU. Vintage.", 0);

    /* lines per frame: timer 1 counts hblanks between two vblanks */
    while (!(I_STAT & 1))
        ;
    I_STAT = ~1;
    T1_MODE = 0x0100;                   /* hblank clock; writing the mode resets the count */
    while (!(I_STAT & 1))
        ;
    lines = T1_CNT & 0xFFFF;
    I_STAT = ~1;
    /* refresh: timer 2 at sysclk/8 over 30 frames */
    T2_MODE = 0x0200;
    prev = T2_CNT & 0xFFFF;
    for (frames = 0; frames < 30;) {
        now = T2_CNT & 0xFFFF;
        ticks += (now - prev) & 0xFFFF;
        prev = now;
        if (I_STAT & 1) {
            I_STAT = ~1;
            frames++;
        }
    }
    hz = (int)(423360000 / (ticks / 30));       /* 33.8688 MHz / 8, in 1/100 Hz */
    q = sint(v, lines);
    q = scpy(q, " lines, ");
    q = sint(q, hz / 100);
    *q++ = '.';
    if (hz % 100 < 10)
        *q++ = '0';
    q = sint(q, hz % 100);
    scpy(q, GPUSTAT & 0x00100000 ? " Hz (PAL)" : " Hz (NTSC)");
    add("Video", v, "Measured, not assumed.", 0);
}

static char *pad_name(int id)
{
    switch (id) {
    case -1: return "nothing";
    case 0x41: return "digital pad";
    case 0x73: return "analog (DualShock)";
    case 0x53: return "analog joystick";
    case 0x12: return "mouse";
    case 0x23: return "NeGcon";
    case 0x63: return "GunCon";
    case 0x31: return "Konami gun";
    }
    return "something new";
}

static void mc_row(char *label, int port)
{
    static u8 f[128];
    char v[48], *q;
    int r, k, used = 0;

    r = mc_read(port, 0, f);
    if (r == -1) {
        add(label, "empty slot", 0, 0);
        return;
    }
    if (r || f[0] != 'M' || f[1] != 'C') {
        add(label, "card, unformatted", "Or very confused.", 0);
        return;
    }
    for (k = 1; k < 16; k++)
        if (mc_read(port, k, f) == 0 && (f[0] & 0xF0) == 0x50)
            used++;
    q = scpy(v, "formatted, ");
    q = sint(q, used);
    scpy(q, " of 15 blocks used");
    add(label, v, used ? 0 : "Empty. Room for 15 frozen frogs.", 0);
}

static void probe_ports(void)
{
    char v[48], *q;
    u32 m;

    add("Ports", 0, 0, 1);
    add("Pad 1", pad_name(pad_id(0)), 0, 0);
    add("Pad 2", pad_name(pad_id(1)), 0, 0);
    mc_row("Card 1", 0);
    mc_row("Card 2", 1);
    m = WIN(0x0C00);
    if (m == 0x45504950) {
        q = scpy(v, "PSX-PIO board, v");
        q = sint(q, WIN(0x0C04));
        scpy(q, WIN(0x0C08) & 1 ? ", host on" : ", no host");
        add("Parallel", v, "Our board! Hi from the Mac.", 0);
    } else if (seq((char *)0x1F000084, "Licensed by Sony", 16))
        add("Parallel", "cartridge ROM", "A cheat cart. Cirno needs none.", 0);
    else
        add("Parallel", "nothing", 0, 0);
}

static void verdict(void)
{
    char v[48], *q;

    add("Verdict", 0, 0, 1);
    q = scpy(v, *series ? series : "a PlayStation");
    if (bios_region) {
        q = scpy(q, ", ");
        *q++ = bios_region;
        *q = 0;
    }
    add("Probably", v, 0, 0);
    if (board_bios && board_bios != '?' && bios_major && bios_major != board_bios)
        add("But", "BIOS and board disagree",
            "ROM swap, flash carrier, or emulator.", 0);
    add("Strength", "\200 / \200", "The strongest.", 0);
}

/* ------------------------------------------------------------------------------ screen */
#define PX 14
#define PY 32
#define PW 292
#define PH 184
#define TX (PX + 10)
#define VX (PX + 90)

static int row_h(ROW *r)
{
    if (r->kind == 1)
        return 15;
    return r->note[0] ? 22 : 12;
}

static void draw(int sy, int busy)
{
    int i, y, h, total = 0, max, thumb, track = PH - 8;
    char *title = "Console Report";
    u32 c0, c1;

    frame_begin(0);
    backdrop();
    text_outline((SCREEN_W - text_width(title, 2)) / 2, 8, title, 2,
                 RGB(255, 255, 255), RGB(150, 230, 255), RGB(4, 8, 28), 0, 0);
    rect_vgrad(PX, PY, PW, PH, RGB(6, 14, 38), RGB(3, 8, 24), BLEND_NONE);
    rect(PX, PY, PW, 1, RGB(120, 200, 255), BLEND_NONE);
    rect(PX, PY + PH - 1, PW, 1, RGB(60, 110, 170), BLEND_NONE);
    clip_rect(PX + 1, PY + 2, PW - 2, PH - 4);
    y = PY + 6 - sy;
    for (i = 0; i < nrows; i++) {
        ROW *r = &rows[i];
        h = row_h(r);
        if (y > PY - 30 && y < PY + PH) {
            if (r->kind == 1) {
                text(TX, y + 3, r->label, 1, RGB(255, 120, 130), RGB(220, 50, 70), BLEND_NONE);
                rect_hgrad(TX + text_width(r->label, 1) + 6, y + 7, 120, 1, RGB(120, 40, 50), RGB(0, 0, 0), BLEND_ADD);
            } else {
                c0 = r->kind == 2 ? RGB(255, 225, 150) : RGB(255, 255, 255);
                c1 = r->kind == 2 ? RGB(230, 160, 80) : RGB(170, 220, 255);
                text(TX, y, r->label, 1, RGB(120, 200, 255), RGB(80, 150, 220), BLEND_NONE);
                text(VX, y, r->value, 1, c0, c1, BLEND_NONE);
                if (r->note[0])
                    text(VX, y + 10, r->note, 1, RGB(110, 130, 170), RGB(80, 100, 140), BLEND_NONE);
            }
        }
        y += h;
        total += h;
    }
    if (busy) {
        int k = (frame_count / 6) % 4;
        text(TX, y + 2, k == 0 ? "probing" : k == 1 ? "probing." : k == 2 ? "probing.." : "probing...", 1,
             RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
    }
    clip_reset();
    max = total + 16 - (PH - 8);
    rect(PX + PW - 8, PY + 4, 2, track, RGB(20, 40, 70), BLEND_NONE);
    if (max > 0) {
        thumb = track * (PH - 8) / (total + 16);
        rect(PX + PW - 9, PY + 4 + (track - thumb) * (sy > max ? max : sy) / max, 4, thumb,
             RGB(120, 200, 255), BLEND_NONE);
    }
    rect(0, 222, SCREEN_W, 18, RGB(0, 4, 16), BLEND_HALF);
    text(12, 226, "\204 Scroll   \207 Re-measure SCEx   \202 Back", 1, RGB(150, 180, 220), RGB(110, 140, 190),
         BLEND_NONE);
    frame_end();
}

static int content_h(void)
{
    int i, t = 0;
    for (i = 0; i < nrows; i++)
        t += row_h(&rows[i]);
    return t + 16;
}

void report(void)
{
    int step = 0, wait = 0, ty = 0, sy16 = 0, follow = 1, done = 0, max;

    nrows = 0;
    series = "";
    bios_region = bios_major = board_bios = 0;
    for (;;) {
        pad_poll();
        if (pad_pressed & (PAD_CIRCLE | PAD_CROSS | PAD_START))
            break;
        if ((pad_pressed & PAD_TRIANGLE) && step == 9 && scex_live_row >= 0)
            step = 5;                   /* run the live SCEx sample again */
        if (pad_pressed & PAD_DOWN) {
            ty += 24;
            follow = 0;
        }
        if (pad_pressed & PAD_UP) {
            ty -= 24;
            follow = 0;
        }
        if (wait > 0)
            wait--;
        else
            switch (step) {
            case 0: probe_software(); step++; break;
            case 1: probe_cd(); step++; break;
            case 2: probe_scex_boot(); step++; break;
            case 3: probe_hardware(); step++; break;
            case 4: probe_ports(); step++; break;
            case 5: scex_live_start(); wait = 90; step++; break;
            case 6: scex_live_finish(); step = done ? 9 : 7; break;
            case 7: verdict(); done = 1; step = 9; break;
            default: break;
            }
        max = content_h() - (PH - 8);
        if (max < 0)
            max = 0;
        if (follow)
            ty = max;
        if (ty < 0)
            ty = 0;
        if (ty > max)
            ty = max;
        sy16 += (ty * 16 - sy16) / 4;
        draw(sy16 / 16, step < 9);
    }
}
