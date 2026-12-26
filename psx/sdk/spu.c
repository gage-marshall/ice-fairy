/*
 * SPU driver (spu.h). Samples go up over DMA channel 4 (SPUCNT transfer mode 2). Voices use an
 * instant attack, hold at full level, and release instantly: each sample ends on a silent block
 * flagged "end", where the voice releases, so a one-shot never plays past its end.
 */
#include "gpu.h"
#include "spu.h"

#define SPU16(o)    (*(volatile u16 *)(0x1F801C00 + (o)))
#define V_VOLL(v)   SPU16((v) * 16 + 0)
#define V_VOLR(v)   SPU16((v) * 16 + 2)
#define V_PITCH(v)  SPU16((v) * 16 + 4)
#define V_ADDR(v)   SPU16((v) * 16 + 6)
#define V_ADSR1(v)  SPU16((v) * 16 + 8)
#define V_ADSR2(v)  SPU16((v) * 16 + 10)
#define MVOL_L      SPU16(0x180)
#define MVOL_R      SPU16(0x182)
#define RVOL_L      SPU16(0x184)
#define RVOL_R      SPU16(0x186)
#define KON_LO      SPU16(0x188)
#define KON_HI      SPU16(0x18A)
#define KOFF_LO     SPU16(0x18C)
#define KOFF_HI     SPU16(0x18E)
#define PMON_LO     SPU16(0x190)
#define PMON_HI     SPU16(0x192)
#define NON_LO      SPU16(0x194)
#define NON_HI      SPU16(0x196)
#define EON_LO      SPU16(0x198)
#define EON_HI      SPU16(0x19A)
#define CDVOL_L     SPU16(0x1B0)
#define CDVOL_R     SPU16(0x1B2)
#define XFER_ADDR   SPU16(0x1A6)
#define SPUCNT      SPU16(0x1AA)
#define XFER_CTRL   SPU16(0x1AC)
#define SPUSTAT     SPU16(0x1AE)
#define REVERB_BASE SPU16(0x1A2)
#define REVERB(i)   SPU16(0x1C0 + (i) * 2)

#define D4_MADR (*(volatile u32 *)0x1F8010C0)
#define D4_BCR  (*(volatile u32 *)0x1F8010C4)
#define D4_CHCR (*(volatile u32 *)0x1F8010C8)
#define DPCR    (*(volatile u32 *)0x1F8010F0)

static int next_voice;

unsigned short spu_hall[32] = {
    0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000,
    0x6000, 0x5C00, 0x15BA, 0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1,
    0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1, 0x0A00, 0x06CD,
    0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000,
};
static u32 eon;                         /* EON's bits: the SPU's own register is not read back */

static void wait_mode(int m)            /* SPUSTAT's low bits follow SPUCNT's after a moment */
{
    int t = 0;
    while ((SPUSTAT & 0x3F) != (SPUCNT & 0x3F) && ++t < 100000)
        ;
    (void)m;
}

void spu_init(void)
{
    int v;

    SPUCNT = 0;
    wait_mode(0);
    MVOL_L = MVOL_R = 0;
    KOFF_LO = 0xFFFF;
    KOFF_HI = 0x00FF;
    SPUCNT = 0xC000;                    /* on, unmuted, transfers stopped */
    wait_mode(0);
    XFER_CTRL = 0x0004;                 /* normal transfer fill */
    RVOL_L = RVOL_R = 0;
    PMON_LO = PMON_HI = NON_LO = NON_HI = EON_LO = EON_HI = 0;
    SPUCNT = 0xC000;                    /* reverb off until spu_reverb */
    eon = 0;
    CDVOL_L = CDVOL_R = 0;
    for (v = 0; v < 24; v++) {
        V_VOLL(v) = V_VOLR(v) = 0;
        V_ADSR1(v) = 0x000F;            /* attack at once, decay to sustain level max */
        V_ADSR2(v) = 0x1F00;            /* sustain: hold; release: linear, fastest */
    }
    MVOL_L = MVOL_R = 0x3FFF;
    DPCR |= 0x000B0000;                 /* DMA channel 4 (SPU) on */
    next_voice = 0;
}

void spu_upload(u32 addr, u32 *data, u32 bytes)
{
    SPUCNT = (SPUCNT & ~0x30);
    wait_mode(0);
    XFER_ADDR = addr >> 3;
    SPUCNT = (SPUCNT & ~0x30) | 0x20;   /* DMA write */
    wait_mode(2);
    D4_MADR = (u32)data;
    D4_BCR = (bytes / 64) << 16 | 16;   /* blocks of 16 words */
    D4_CHCR = 0x01000201;               /* from RAM, sync to the SPU's requests, start */
    while (D4_CHCR & 0x01000000)
        ;
    while (SPUSTAT & 0x0400)            /* the SPU's own transfer busy flag */
        ;
    SPUCNT = (SPUCNT & ~0x30);
    wait_mode(0);
}

void spu_play_voice(int v, u32 addr, int pitch, int vol, int pan)
{
    int l, r;
    u16 bit = 1 << (v & 15);

    if (pan < -128) pan = -128;
    if (pan > 127) pan = 127;
    l = vol * (128 - (pan > 0 ? pan : 0)) / 128;
    r = vol * (128 + (pan < 0 ? pan : 0)) / 128;
    if (v < 16)                         /* cut whatever this voice was playing */
        KOFF_LO = bit;
    else
        KOFF_HI = bit;
    V_VOLL(v) = l & 0x3FFF;
    V_VOLR(v) = r & 0x3FFF;
    V_PITCH(v) = pitch > 0x3FFF ? 0x3FFF : pitch;
    V_ADDR(v) = addr >> 3;
    if (v < 16)
        KON_LO = bit;
    else
        KON_HI = bit;
}

int spu_play(u32 addr, int pitch, int vol, int pan)
{
    int v = next_voice;

    next_voice = (next_voice + 1) & 15;
    spu_play_voice(v, addr, pitch, vol, pan);
    return v;
}

void spu_reverb(unsigned short *preset, u32 size, int vol)
{
    static u32 zero[256];
    u32 base = (0x80000 - size) & ~7, a;
    int i;

    SPUCNT = SPUCNT & ~0x0080;          /* stop the reverb writing its work area while we set it up */
    RVOL_L = RVOL_R = 0;
    for (a = base; a < 0x80000; a += sizeof zero)   /* the last block may wrap to the capture buffers at 0 */
        spu_upload(a, zero, sizeof zero);
    REVERB_BASE = base >> 3;
    for (i = 0; i < 32; i++)
        REVERB(i) = preset[i];
    RVOL_L = RVOL_R = vol;
    SPUCNT = SPUCNT | 0x0080;           /* reverb master enable */
}

void spu_reverb_voice(int v, int on)
{
    if (on)
        eon |= 1 << v;
    else
        eon &= ~(1 << v);
    EON_LO = eon & 0xFFFF;
    EON_HI = eon >> 16;
}

void spu_stop_all(void)
{
    KOFF_LO = 0xFFFF;
    KOFF_HI = 0x00FF;
}
