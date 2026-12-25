/* Matrix helpers for the GTE (gte.h). */
#include "gpu.h"
#include "gte.h"
#include "sin1k.h"

int isin1k(int a) { return sin1k[a & 1023]; }
int icos1k(int a) { return sin1k[(a + 256) & 1023]; }

void mat_mul(int *a, int *b, int *o)
{
    int i, j;

    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            o[i * 3 + j] = (a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j]) >> 12;
}

void mat_pack(int *m, u32 *o)
{
    o[0] = (m[0] & 0xFFFF) | (u32)m[1] << 16;
    o[1] = (m[2] & 0xFFFF) | (u32)m[3] << 16;
    o[2] = (m[4] & 0xFFFF) | (u32)m[5] << 16;
    o[3] = (m[6] & 0xFFFF) | (u32)m[7] << 16;
    o[4] = m[8] & 0xFFFF;
}

void mat_rotate(int ax, int ay, int az, int *r)
{
    int rx[9], ry[9], rz[9], t[9];
    int c, s;

    c = icos1k(ax); s = isin1k(ax);
    rx[0] = 4096; rx[1] = 0; rx[2] = 0; rx[3] = 0; rx[4] = c; rx[5] = -s; rx[6] = 0; rx[7] = s; rx[8] = c;
    c = icos1k(ay); s = isin1k(ay);
    ry[0] = c; ry[1] = 0; ry[2] = s; ry[3] = 0; ry[4] = 4096; ry[5] = 0; ry[6] = -s; ry[7] = 0; ry[8] = c;
    c = icos1k(az); s = isin1k(az);
    rz[0] = c; rz[1] = -s; rz[2] = 0; rz[3] = s; rz[4] = c; rz[5] = 0; rz[6] = 0; rz[7] = 0; rz[8] = 4096;
    mat_mul(ry, rx, t);
    mat_mul(rz, t, r);
}

void gte_matrix(int *m, int tx, int ty, int tz)
{
    u32 p[5];

    mat_pack(m, p);
    gte_set_rt(p, tx, ty, tz);
}

void gte_lights(int *dir, int *col, int *m)
{
    int llm[9];
    u32 a[5], b[5];

    mat_mul(dir, m, llm);           /* each light's direction in object space: l^T R */
    mat_pack(llm, a);
    mat_pack(col, b);
    gte_set_light(a, b);
}
