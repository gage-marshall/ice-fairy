/* Host files (host.h). The host stages a marker page while it serves files; each call first maps it, so a
   program whose host went away gets -1 instead of stopping at a break nobody answers. */
#include "pipe.h"
#include "gpu.h"
#include "sys.h"
#include "host.h"

#define HC_OPEN     1
#define HC_CLOSE    2
#define HC_READ     3
#define HC_WRITE    4
#define HC_SEEK     5

#define HOST_PAGE   0x48430000              /* tools/psxpipe/host.py HOST_PAGE */
#define HOST_MAGIC  0x54534F48              /* "HOST" */

extern int host_call(int op, int a, int b, int c);

static u32 st(u32 off)
{
    u32 a, b;

    do {
        a = PIPE_U32(PIPE_STATUS + off);
        b = PIPE_U32(PIPE_STATUS + off);
    } while (a != b);
    return a;
}

int host_present(void)
{
    int i;

    if (!monitor_present())
        return 0;
    PIPE_U32(PIPE_W_PAGE) = HOST_PAGE;
    for (i = 0; i < 400; i++)               /* the board maps a page in ~30 us; give up after ~2 ms */
        if (st(ST_PAGE_MAPPED) == HOST_PAGE)
            return PIPE_U32(PIPE_APERTURE) == HOST_MAGIC;
    return 0;
}

int host_open(char *name, int mode)
{
    return host_present() ? host_call(HC_OPEN, (int)name, mode, 0) : -1;
}

int host_close(int fd)
{
    return host_present() ? host_call(HC_CLOSE, fd, 0, 0) : -1;
}

int host_read(int fd, void *buf, int len)
{
    return host_present() ? host_call(HC_READ, fd, (int)buf, len) : -1;
}

int host_write(int fd, void *buf, int len)
{
    return host_present() ? host_call(HC_WRITE, fd, (int)buf, len) : -1;
}

int host_seek(int fd, int off, int whence)
{
    return host_present() ? host_call(HC_SEEK, fd, off, whence) : -1;
}

int host_load(char *name, void *buf, int max)
{
    int fd, n;

    fd = host_open(name, HOST_READ);
    if (fd < 0)
        return -1;
    n = host_read(fd, buf, max);
    host_close(fd);
    return n;
}

int host_save(char *name, void *buf, int len)
{
    int fd, n;

    fd = host_open(name, HOST_WRITE);
    if (fd < 0)
        return -1;
    n = host_write(fd, buf, len);
    host_close(fd);
    return n;
}
