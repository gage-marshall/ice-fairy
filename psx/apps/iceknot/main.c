/*
 * Ice Knot: a GTE + SPU demo (tools/psxapp.py run iceknot).
 *
 * Three torus knots, 768 vertices and 1536 triangles each, with the same topology so the demo can morph
 * one into the next. Every frame the GTE projects all vertices (RTPT, three at a time) and lights all
 * normals with three coloured lights (NCCT, writing finished gouraud-triangle colour words); the CPU only
 * culls back faces and drops each triangle into a 1024-bucket ordering table, cleared by DMA channel 6.
 * The GPU draws the table by linked-list DMA over a falling-snow backdrop. The SPU plays a little song on
 * two synthesized instruments (assets.py), and the knot pulses with the bass.
 *
 * Pad: X next knot, O pause the spin, up/down zoom, TRIANGLE hides the HUD.
 */
#include "psx.h"
#include "assets.h"


#define OT_N        1024
#define LINES       263
#define HOLD        420             /* frames on each knot */
#define MORPH       100             /* frames of morphing to the next */
#define STEP_LINES  (14 * 263)      /* sequencer: scanlines per sixteenth (about 64 BPM), by the clock,
                                       not the frame rate */
#define N_SNOW      140
#define BELL_ADDR   0x1010          /* SPU RAM: past the reserved capture buffers */
#define BASS_ADDR   (BELL_ADDR + BELL_BYTES)

static u32 ots[2][OT_N];          /* pipelined: the GPU reads last frame's while we fill this one */
static u32 mv[N_VERTS * 2], mn[N_VERTS * 2];
static u32 sxy[N_VERTS], sz[N_VERTS], col[N_VERTS];
static short snow_x[N_SNOW], snow_y[N_SNOW], snow_v[N_SNOW], snow_s[N_SNOW];


/* the lights, in camera space (x right, y down, z into the screen): directions toward each light */
static int light_dir[9] = {
    -1700, -2350, -2900,            /* key: upper left, in front */
     2800,   900,  2800,            /* rim: right, behind */
        0,  3700, -1700,            /* fill: from below */
};
/* their colours, as columns: key icy white, rim magenta, fill deep cyan */
static int light_col[9] = {
    3500, 3900,  500,
    3800, 1300, 1500,
    4096, 3400, 2300,
};

static void morph(u32 *a, u32 *b, u32 *o, int t)    /* t 0..256 */
{
    int i, x, y, z, ax, ay, az;

    for (i = 0; i < N_VERTS * 2; i += 2) {
        ax = (short)a[i]; ay = (int)a[i] >> 16; az = (int)a[i + 1];
        x = ax + ((((short)b[i]) - ax) * t >> 8);
        y = ay + ((((int)b[i] >> 16) - ay) * t >> 8);
        z = az + ((((int)b[i + 1]) - az) * t >> 8);
        o[i] = (x & 0xFFFF) | (u32)y << 16;
        o[i + 1] = z;
    }
}

static int draw_knot(u32 *ot)
{
    unsigned short *ix = tri_idx;
    int i, a, b, c, x0, y0, z, drawn = 0;
    u32 *p, s0, s1, s2;

    for (i = 0; i < N_TRIS; i++, ix += 3) {
        a = ix[0]; b = ix[1]; c = ix[2];
        s0 = sxy[a]; s1 = sxy[b]; s2 = sxy[c];
        x0 = (short)s0; y0 = (int)s0 >> 16;
        if (((short)s1 - x0) * (((int)s2 >> 16) - y0) - (((int)s1 >> 16) - y0) * ((short)s2 - x0) >= 0)
            continue;                                   /* facing away */
        z = (sz[a] + sz[b] + sz[c]) >> 4;
        if (z >= OT_N)
            z = OT_N - 1;
        p = prim_ot(ot, z, 6);
        p[0] = col[a]; p[1] = s0;
        p[2] = col[b]; p[3] = s1;
        p[4] = col[c]; p[5] = s2;
        drawn++;
    }
    return drawn;
}

static void snow_init(void)
{
    int i;

    for (i = 0; i < N_SNOW; i++) {
        snow_x[i] = rnd() % (SCREEN_W * 16);
        snow_y[i] = rnd() % (SCREEN_H * 16);
        snow_s[i] = 1 + (rnd() & 1) + (i < 20);
        snow_v[i] = 6 + rnd() % 18 + snow_s[i] * 6;
    }
}

static void snow_draw(int wind)
{
    int i, s;

    blend_mode(BLEND_ADD);
    for (i = 0; i < N_SNOW; i++) {
        snow_y[i] += snow_v[i];
        snow_x[i] += wind * snow_s[i] / 2 + (isin1k(frame_count * 4 + i * 37) >> 10);
        if (snow_y[i] >= SCREEN_H * 16) {
            snow_y[i] -= SCREEN_H * 16;
            snow_x[i] = rnd() % (SCREEN_W * 16);
        }
        if (snow_x[i] < 0) snow_x[i] += SCREEN_W * 16;
        if (snow_x[i] >= SCREEN_W * 16) snow_x[i] -= SCREEN_W * 16;
        s = snow_s[i];
        rect(snow_x[i] >> 4, snow_y[i] >> 4, s, s, s == 3 ? RGB(120, 140, 170) : RGB(60, 75, 100), BLEND_ADD);
    }
}

static char *num(char *d, int v)
{
    char t[12];
    int n = 0;

    if (v < 0) { *d++ = '-'; v = -v; }
    do { t[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n)
        *d++ = t[--n];
    *d = 0;
    return d;
}

static char *cat(char *d, char *s)
{
    while (*s)
        *d++ = *s++;
    *d = 0;
    return d;
}

int main(void)
{
    int knot = 0, next = 1, phase = 0, step = 0, spin = 1;
    u32 seq_lines = 0, t_last = 0, now;
    int ax = 0, ay = 0, az = 0, zoom = 3500, pulse = 0, flash = 0, hud = 1, drawn = 0;
    int t, r[9];
    u32 *v, *n;
    char line[64], *d;

    gpu_init();
    gpu_pipeline(1);
    pad_init();
    spu_init();
    spu_upload(BELL_ADDR, bell_adpcm, BELL_BYTES);
    spu_upload(BASS_ADDR, bass_adpcm, BASS_BYTES);
    spu_reverb(spu_hall, SPU_HALL_SIZE, 0x3800);
    gte_on();
    gte_set_screen(160 << 16, 120 << 16, 300);
    gte_set_bk(0x140, 0x180, 0x280);
    snow_init();
    printf("Ice Knot: %d vertices, %d triangles per knot, %d knots\n", N_VERTS, N_TRIS, N_KNOTS);

    for (;;) {
        pad_poll();
        if (pad_pressed & PAD_CROSS && phase < HOLD)
            phase = HOLD;
        if (pad_pressed & PAD_CIRCLE)
            spin ^= 1;
        if (pad_pressed & PAD_TRIANGLE)
            hud ^= 1;
        if (pad_held & PAD_UP && zoom > 2200)
            zoom -= 40;
        if (pad_held & PAD_DOWN && zoom < 7000)
            zoom += 40;

        /* the song: a sixteenth every STEP_LINES scanlines (root counter 1 wraps every 65536: fine
           for one loop) */
        now = HBLANKS();
        seq_lines += (now - t_last) & 0xFFFF;
        t_last = now;
        if (seq_lines >= STEP_LINES) {
            seq_lines -= STEP_LINES;
            if (seq_lines >= STEP_LINES)
                seq_lines = 0;                          /* after a halt: carry on, no catch-up burst */
            if (song_lead[step])
                spu_reverb_voice(spu_play(BELL_ADDR, song_lead[step], 0x1C00, isin1k(step * 48) >> 6), 1);
            if (song_bass[step]) {
                spu_reverb_voice(spu_play(BASS_ADDR, song_bass[step], 0x3400, 0), 0);
                if (step % 4 == 0)
                    pulse = 160;
            }
            if (step % 16 == 0)
                flash = 48;
            step = (step + 1) % N_STEPS;
        }

        /* which mesh: hold, then morph to the next */
        if (++phase >= HOLD + MORPH) {
            phase = 0;
            knot = next;
            next = (next + 1) % N_KNOTS;
            printf("Ice Knot: %s\n", knot_name[knot]);
        }
        if (phase < HOLD) {
            v = knot_v[knot];
            n = knot_n[knot];
        } else {
            t = (phase - HOLD) * 256 / MORPH;
            t = t * t * (768 - 2 * t) >> 16;                /* smoothstep */
            morph(knot_v[knot], knot_v[next], mv, t);
            morph(knot_n[knot], knot_n[next], mn, t);
            v = mv;
            n = mn;
        }

        if (spin) {
            ax += 3;
            ay += 5;
            az = isin1k(frame_count * 2) >> 6;
        }
        mat_rotate(ax, ay, az, r);
        gte_matrix(r, 0, 0, zoom + 200 - pulse);
        gte_lights(light_dir, light_col, r);

        frame_begin(RGB(2, 3, 10));
        rect_vgrad(0, 0, SCREEN_W, SCREEN_H, RGB(4, 8, 30 + flash / 3), RGB(20 + flash, 10, 40 + flash), BLEND_NONE);
        snow_draw(isin1k(frame_count) >> 9);

        gte_rtpt(v, sxy, sz, N_VERTS);
        gte_ncct(n, col, N_VERTS, 0x30000000 | RGB(170, 180, 200));
        ot_clear(ots[frame_count & 1], OT_N);
        drawn = draw_knot(ots[frame_count & 1]);
        ot_draw(ots[frame_count & 1], OT_N);

        if (hud) {
            text_outline(10, 8, "ICE KNOT", 2, RGB(255, 255, 255), RGB(140, 200, 255), RGB(10, 20, 60), 0, 0);
            text(12, 30, phase < HOLD ? knot_name[knot] : "MORPHING", 1, RGB(190, 220, 255), RGB(120, 160, 220), BLEND_NONE);
            d = cat(line, "GTE RTPT+NCCT ");
            d = num(d, N_VERTS);
            d = cat(d, " VERTS  ");
            d = num(d, drawn);
            cat(d, " TRIS");
            text(10, SCREEN_H - 30, line, 1, RGB(150, 170, 200), RGB(100, 120, 160), BLEND_NONE);
            d = cat(line, "CPU ");
            d = num(d, frame_cpu_lines * 100 / LINES);
            d = cat(d, "%  GPU WAIT ");
            d = num(d, frame_gpu_lines * 100 / LINES);
            d = cat(d, "%  ");
            d = num(d, frame_flip_lines ? (15734 + frame_flip_lines / 2) / frame_flip_lines : 0);
            cat(d, " FPS");
            text(10, SCREEN_H - 18, line, 1, RGB(150, 170, 200), RGB(100, 120, 160), BLEND_NONE);
        }
        frame_end();

        if (pulse > 0)
            pulse -= 16;
        if (flash > 0)
            flash -= 3;
    }
    return 0;
}
