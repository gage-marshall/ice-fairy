/*
 * CD-ROM, polled (interrupts stay masked): plain reads, ISO 9660 lookup, and streaming with XA
 * ADPCM audio played by the controller straight into the SPU.
 */
int cd_init(void);                                 /* after a reset: Init, then wait (seconds) for the drive to
                                                      spin up and judge the disc; 0 with a readable disc */
int cd_read(int lba, int n, void *buf);            /* 2048-byte sectors; 0 on success */
int cd_find(char *name, int *lba, int *size);      /* "NAME.EXT;1" in the root; 0 if found */

void cd_audio_on(void);                            /* SPU + CD volume for XA playback */
int cd_stream_start(int lba);                      /* 2x, XA ADPCM on (file 1, channel 0), ReadS */
int cd_stream_poll(void *dst);                     /* 1 if a data sector was read into dst */
void cd_stream_stop(void);
extern int cd_errors;

/* diagnostics: a command's first interrupt type (3 ack, 5 error, 0 timeout) and response bytes */
int cd_command(int c, unsigned char *p, int np, unsigned char *r, int *nr);
int cd_next(unsigned char *r, int *nr);             /* the next interrupt (e.g. GetID's second) */
int cd_seek(int lba);
