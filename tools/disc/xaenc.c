/*
 * XA ADPCM encoder: 37800 Hz stereo s16le on stdin -> 2304-byte sector payloads on stdout
 * (18 sound groups of 128 bytes; the CD controller decodes them straight into the SPU).
 *
 *   cc -O2 -o xaenc xaenc.c && ffmpeg ... -ar 37800 -ac 2 -f s16le - | ./xaenc > out.xa
 *
 * Group layout (4-bit, psx-spx "CDROM XA Audio ADPCM"): bytes 4..11 are the 8 sound units'
 * parameters (filter << 4 | shift), 0..3 and 12..15 copies of 4..7 and 8..11; bytes 16..127
 * hold 28 words, unit k's nibble for sample i at byte 16 + 4i + k/2 (low nibble for even k).
 * Stereo: even units left, odd units right. Decoding (what we simulate):
 *   s = (signed4(nibble) << 12 >> shift) + ((old * K0 + older * K1 + 32) >> 6), clamped.
 * Each unit takes the filter/shift with the least squared error, decoder state carried along.
 */
#include <stdio.h>
#include <string.h>

static const int K0[4] = { 0, 60, 115, 98 }, K1[4] = { 0, 0, -52, -55 };

static int clamp16(int v)
{
    return v < -32768 ? -32768 : v > 32767 ? 32767 : v;
}

/* encode 28 samples; state[0] = old, state[1] = older. Returns the parameter byte. */
static int encode_unit(const short *x, int stride, int *state, unsigned char *nib)
{
    int best_f = 0, best_s = 0, f, sh, i;
    double best = 1e300;
    unsigned char q_best[28];

    for (f = 0; f < 4; f++) {
        for (sh = 0; sh <= 12; sh++) {
            int s1 = state[0], s2 = state[1];
            double err = 0;
            unsigned char q[28];
            for (i = 0; i < 28; i++) {
                int pred = (s1 * K0[f] + s2 * K1[f] + 32) >> 6;
                int d = x[i * stride] - pred;
                int step = 1 << (12 - sh);
                int n = (d >= 0 ? d + step / 2 : d - step / 2) / step;
                int dec;
                if (n > 7) n = 7;
                if (n < -8) n = -8;
                dec = clamp16(((short)(n << 12) >> sh) + pred);
                err += (double)(x[i * stride] - dec) * (x[i * stride] - dec);
                if (err >= best)
                    break;
                q[i] = n & 15;
                s2 = s1;
                s1 = dec;
            }
            if (i == 28 && err < best) {
                best = err;
                best_f = f;
                best_s = sh;
                memcpy(q_best, q, 28);
            }
        }
    }
    /* replay the winner to update the state */
    for (i = 0; i < 28; i++) {
        int pred = (state[0] * K0[best_f] + state[1] * K1[best_f] + 32) >> 6;
        int n = (signed char)(q_best[i] << 4) >> 4;
        int dec = clamp16(((short)(n << 12) >> best_s) + pred);
        state[1] = state[0];
        state[0] = dec;
    }
    memcpy(nib, q_best, 28);
    return best_f << 4 | best_s;
}

int main(void)
{
    static short pcm[2016 * 2];
    unsigned char out[2304], nib[28];
    int state[2][2] = { { 0, 0 }, { 0, 0 } }, sectors = 0;
    size_t got;

    while ((got = fread(pcm, 4, 2016, stdin)) > 0) {
        int g, u, i;
        if (got < 2016)
            memset(pcm + got * 2, 0, (2016 - got) * 4);
        memset(out, 0, sizeof out);
        for (g = 0; g < 18; g++) {
            unsigned char *grp = out + g * 128;
            for (u = 0; u < 8; u++) {
                int ch = u & 1;
                const short *x = pcm + ((g * 4 + u / 2) * 28) * 2 + ch;
                int p = encode_unit(x, 2, state[ch], nib);
                grp[4 + u] = p;
                for (i = 0; i < 28; i++)
                    grp[16 + 4 * i + u / 2] |= nib[i] << ((u & 1) * 4);
            }
            memcpy(grp, grp + 4, 4);
            memcpy(grp + 12, grp + 8, 4);
        }
        fwrite(out, 1, sizeof out, stdout);
        sectors++;
    }
    fprintf(stderr, "xaenc: %d sectors (%.2f s)\n", sectors, sectors * 2016 / 37800.0);
    return 0;
}
