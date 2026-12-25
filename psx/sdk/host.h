/*
 * Host files: read and write files on the computer the board is plugged into, while the program runs from
 * the host (psxapp.py run, or the psx MCP tools). A development harness in the spirit of Sony's PCdrv:
 * each call executes a `break`, the monitor stops the program, the host serves the call through the
 * monitor (peek, poke, set v0) and continues it. A call costs a few milliseconds; the program is stopped
 * meanwhile, so make few, large ones.
 *
 * Files live under the host's file root (build/hostfs/NAME by default). Names are relative, with '/'.
 * Without a host serving files (booted from a disc, or nothing attached) every call returns -1 at once,
 * so a program can keep a disc or memory card path for the same data.
 */
#define HOST_READ    0      /* an existing file, to read */
#define HOST_WRITE   1      /* create or truncate, to write */
#define HOST_APPEND  2      /* create if missing; every write goes to the end */
#define HOST_UPDATE  3      /* create if missing; read and write anywhere */

#define HOST_SET     0      /* host_seek whence */
#define HOST_CUR     1
#define HOST_END     2

int host_present(void);                         /* 1 if a host is serving files right now */
int host_open(char *name, int mode);            /* a file handle >= 0, or -1 */
int host_read(int fd, void *buf, int len);      /* bytes read (0 at the end), or -1 */
int host_write(int fd, void *buf, int len);     /* bytes written, or -1 */
int host_seek(int fd, int off, int whence);     /* the new position, or -1 */
int host_close(int fd);
int host_load(char *name, void *buf, int max);  /* a whole file: bytes read, or -1 */
int host_save(char *name, void *buf, int len);  /* a whole file, replaced: bytes written, or -1 */
