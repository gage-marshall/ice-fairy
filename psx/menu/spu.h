/*
 * SPU sound effects: ADPCM samples uploaded to SPU RAM by DMA, played on voices 0-15 round-robin.
 * Polled like everything else here; no BIOS, no interrupts.
 */
void spu_init(void);                                    /* reset, unmute, reverb/noise/FM off */
void spu_upload(u32 addr, u32 *data, u32 bytes);        /* SPU RAM address, bytes a multiple of 64 */
/* play the sample at SPU address `addr`: pitch 0x1000 = 44.1 kHz, volume 0..0x3FFF, pan -128..127 */
void spu_play(u32 addr, int pitch, int vol, int pan);
void spu_stop_all(void);
