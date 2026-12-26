/*
 * SPU sound effects: ADPCM samples uploaded to SPU RAM by DMA, played on voices 0-15 round-robin.
 * Polled like everything else here; no BIOS, no interrupts.
 */
void spu_init(void);                                    /* reset, unmute, reverb/noise/FM off */
void spu_upload(u32 addr, u32 *data, u32 bytes);        /* SPU RAM address, bytes a multiple of 64 */
/* play the sample at SPU address `addr`: pitch 0x1000 = 44.1 kHz, volume 0..0x3FFF, pan -128..127 */
int spu_play(u32 addr, int pitch, int vol, int pan);    /* returns the voice it used */
/* the same on a voice of the caller's choosing, 0-23 (spu_play's round robin keeps to 0-15): a program
   that manages its own voices, as a game restarting each sound on its own voice */
void spu_play_voice(int v, u32 addr, int pitch, int vol, int pan);
/* Reverb: preset is the 32 registers 0x1C0-0x1FE (dAPF1 ... vRIN) as Sony's presets give them, size the
   work area's bytes (it sits at the top of SPU RAM, below 0x80000; zeroed here), vol the output level
   (0..0x7FFF). spu_reverb_voice sends one voice to it or not. */
void spu_reverb(unsigned short *preset, u32 size, int vol);
void spu_reverb_voice(int v, int on);
/* Sony's "Hall" preset (psx-spx, SPU Reverb Examples): spu_reverb(spu_hall, SPU_HALL_SIZE, 0x3800) */
extern unsigned short spu_hall[32];
#define SPU_HALL_SIZE 0xADE0
void spu_stop_all(void);
