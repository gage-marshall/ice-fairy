/*
 * Frostdelve: a voxel mining game under a polar night (tools/psxapp.py run frostdelve).
 *
 * The world (64 x 64 blocks, 32 deep) is generated from a seed: rolling snow fields, frozen ponds, caves,
 * coal, gold and frost crystals. Each 8x8-column chunk keeps a list of its exposed faces, sorted by
 * direction, rebuilt when a block in it changes. Every frame:
 *   - when the camera moves into another block (or a block changes), the faces within reach that face it
 *     are gathered, with their corners: points on the block grid, each listed once (a stamped cache).
 *     Which faces face the camera only changes at block boundaries, so this is not done every frame;
 *   - every frame the GTE projects all the gathered corners (RTPT, three at a time); faces behind the
 *     camera come back with zero depth and are dropped;
 *   - each face becomes a textured gouraud quad, shaded by its direction and faded by depth, sorted into
 *     an ordering table and drawn by DMA, pipelined with the next frame's work.
 *
 * Pad (digital is fine): up/down walk, left/right turn, L1/R1 strafe, L2/R2 look up/down, SQUARE jump,
 * X mine, O place, TRIANGLE next block, SELECT new world, START hide the HUD.
 */
#include "psx.h"
#include "assets.h"

#define WX      64
#define WZ      64
#define WY      32
#define BS      128                 /* a block, in GTE units (and world units) */
#define SH      7                   /* log2(BS) */
#define R       12                  /* view radius, blocks */
#define LW      (2 * R + 2)         /* the corner cache: (2R+2) x (2R+2) x (WY+1) grid points */
#define LH      (WY + 1)
#define LN      (LW * LW * LH)
#define CHK     8                   /* chunk: 8 x 8 columns, full height */
#define NCX     (WX / CHK)
#define NCZ     (WZ / CHK)
#define NCHUNK  (NCX * NCZ)
#define CHUNK_CAP 4096              /* faces per chunk (a cave-riddled one can pass 2048) */
#define MAXC    4797                /* corners gathered (a multiple of 3), plus the outline's 8 */
#define MAXF    2400                /* faces gathered: 13 words each, in half the packet buffer */
#define OT_N    1024
#define NEAR    40
#define FOG0    450
#define FOG1    (R * BS - 64)
#define TEX_X   768                 /* the tile strip: texture page 12, 4bpp */
#define CLUT_X  768
#define CLUT_Y  484
#define TPAGE   (TEX_X / 64)
#define REACH   (5 * BS)

#define HW      38                  /* the player: half width, height, eye */
#define PH      230
#define EYE     205
#define SPEED   24                  /* per frame, at a steady 30 fps */
#define GRAV    18
#define JUMP    (-94)               /* rises 76+58+40+22+4 = 200 units a frame at a time: clears a block */
#define VMAX    112
#define TURN    24
#define LOOK    16

enum { AIR, STONE, DIRT, SNOWY, ICE, COAL, GOLD, CRYSTAL, BEDROCK, BRICK, NBLOCK };

static char *block_name[NBLOCK] = { "AIR", "STONE", "DIRT", "SNOWY DIRT", "ICE", "COAL ORE", "GOLD ORE",
                                    "FROST CRYSTAL", "BEDROCK", "SNOW BRICK" };
/* tiles: top, sides, bottom */
static unsigned char block_tile[NBLOCK][3] = {
    { 0, 0, 0 }, { TILE_STONE, TILE_STONE, TILE_STONE }, { TILE_DIRT, TILE_DIRT, TILE_DIRT },
    { TILE_SNOW, TILE_SNOW_SIDE, TILE_DIRT }, { TILE_ICE, TILE_ICE, TILE_ICE },
    { TILE_COAL, TILE_COAL, TILE_COAL }, { TILE_GOLD, TILE_GOLD, TILE_GOLD },
    { TILE_CRYSTAL, TILE_CRYSTAL, TILE_CRYSTAL }, { TILE_BEDROCK, TILE_BEDROCK, TILE_BEDROCK },
    { TILE_BRICK, TILE_BRICK, TILE_BRICK },
};
static int placeable[] = { STONE, DIRT, ICE, BRICK, CRYSTAL, GOLD };
#define NPLACE 6

/* directions: -x +x -y(top: y grows downward) +y(bottom) -z +z */
static int ndx[6] = { -1, 1, 0, 0, 0, 0 }, ndy[6] = { 0, 0, -1, 1, 0, 0 }, ndz[6] = { 0, 0, 0, 0, -1, 1 };
static int dir_shade[6] = { 98, 98, 128, 60, 84, 84 };
/* each direction's four corners, (u,v) = (0,0) (1,0) (0,1) (1,1), as grid offsets x, y, z */
static signed char corner_off[6][4][3] = {
    { {0,0,0}, {0,0,1}, {0,1,0}, {0,1,1} }, { {1,0,0}, {1,0,1}, {1,1,0}, {1,1,1} },
    { {0,0,0}, {1,0,0}, {0,0,1}, {1,0,1} }, { {0,1,0}, {1,1,0}, {0,1,1}, {1,1,1} },
    { {0,0,0}, {1,0,0}, {0,1,0}, {1,1,0} }, { {0,0,1}, {1,0,1}, {0,1,1}, {1,1,1} },
};
static int corner_delta[6][4];      /* the same offsets as steps in the corner cache */

static unsigned char world[WY][WZ][WX];
static unsigned short cface[NCHUNK][CHUNK_CAP];    /* x & 7 | (z & 7) << 3 | y << 6 | tile << 11 */
static int max_faces;
static unsigned short cstart[NCHUNK][7];
static unsigned short stamp[LN], cslot[LN], cur_stamp;
static u32 verts[(MAXC + 12) * 2], psxy[MAXC + 12], psz[MAXC + 12];
static unsigned short fslot[MAXF][4];
static unsigned char ftile[MAXF], fshade[MAXF];
static u32 ots[2][OT_N];
static unsigned short fog[512];     /* by sz >> 3: 0..256 (256 does not fit a char) */

static u32 seed;
unsigned short host_pad;            /* buttons the host holds down (a test hook: poke it) */
static unsigned short host_prev;
static int camx, camy, camz, yaw, pitch;        /* the eye, world units; angles in 1024ths of a turn */
static int px, py, pz, vy, on_ground;           /* the player's feet */
static int ncorner, nface, ox, oz, nscan, nfacing, gathered;
static int view_fx, view_fy, view_fz, view_sy, view_cy;     /* this frame's view direction, 4096 long */
static int built_x = -999, built_y, built_z, dirty = 1;

/* ------------------------------------------------------------------------------------- the world */

static u32 hash3(int x, int y, int z)
{
    u32 h = (u32)x * 0x165667B1 + (u32)y * 0x27D4EB2F + (u32)z * 0x85EBCA77 + seed * 0xC2B2AE3D;

    h = (h ^ (h >> 15)) * 0x9E3779B1;
    return h ^ (h >> 13);
}

static int smooth8(int f) { return f * f * (768 - 2 * f) >> 16; }     /* 0..256 */

static int noise2(int x, int z, int sh, int salt)                       /* value noise, 0..255 */
{
    int gx = x >> sh, gz = z >> sh, fx, fz, a, b, c, d;

    fx = smooth8((x & ((1 << sh) - 1)) << (8 - sh));
    fz = smooth8((z & ((1 << sh) - 1)) << (8 - sh));
    a = hash3(gx, salt, gz) & 255;     b = hash3(gx + 1, salt, gz) & 255;
    c = hash3(gx, salt, gz + 1) & 255; d = hash3(gx + 1, salt, gz + 1) & 255;
    a += (b - a) * fx >> 8;
    c += (d - c) * fx >> 8;
    return a + ((c - a) * fz >> 8);
}

/* 3D value noise from a precomputed lattice (hashing every cell took seconds): lat holds the values at
   grid points (gx, gy, gz), (WX >> sh) + 2 by (WY >> sh) + 2 by (WZ >> sh) + 2 */
#define L3(sh)  ((WX >> (sh)) + 2)
static unsigned char lat_a[L3(3) * ((WY >> 3) + 2) * L3(3)], lat_b[L3(2) * ((WY >> 2) + 2) * L3(2)];

static void lattice(unsigned char *lat, int sh, int salt)
{
    int nx = L3(sh), ny = (WY >> sh) + 2, nz = L3(sh), x, y, z;

    for (y = 0; y < ny; y++)
        for (z = 0; z < nz; z++)
            for (x = 0; x < nx; x++)
                lat[(y * nz + z) * nx + x] = hash3(x + salt, y, z) & 255;
}

static int noise3(unsigned char *lat, int x, int y, int z, int sh)
{
    int n = L3(sh), m = (1 << sh) - 1, fx, fy, fz, k, v[2];
    unsigned char *p = lat + (((y >> sh) * n + (z >> sh)) * n + (x >> sh));

    fx = smooth8((x & m) << (8 - sh));
    fy = smooth8((y & m) << (8 - sh));
    fz = smooth8((z & m) << (8 - sh));
    for (k = 0; k < 2; k++, p += n * n) {
        int a = p[0], b = p[1], c = p[n], d = p[n + 1];
        a += (b - a) * fx >> 8;
        c += (d - c) * fx >> 8;
        v[k] = a + ((c - a) * fz >> 8);
    }
    return v[0] + ((v[1] - v[0]) * fy >> 8);
}

static void generate(void)
{
    int x, y, z, h, r;
    unsigned char *col;

    lattice(lat_a, 3, 0);
    lattice(lat_b, 2, 99);
    for (z = 0; z < WZ; z++)
        for (x = 0; x < WX; x++) {
            h = 9 + (noise2(x, z, 4, 1) * 6 + noise2(x, z, 2, 2) * 2) / 256;   /* the surface: 9..16 */
            for (y = 0; y < WY; y++) {
                col = &world[y][z][x];
                if (y < h)
                    *col = AIR;
                else if (y == h)
                    *col = h >= 15 ? ICE : SNOWY;                  /* low ground: frozen ponds */
                else if (y <= h + 3)
                    *col = h >= 15 && y == h + 1 ? ICE : DIRT;
                else if (y == WY - 1 || (y == WY - 2 && (hash3(x, y, z) & 1)))
                    *col = BEDROCK;
                else {
                    *col = STONE;
                    if (y > h + 2 && y < WY - 2 &&
                        (noise3(lat_a, x, y, z, 3) * 3 + noise3(lat_b, x, y, z, 2)) / 4 > 162) {
                        *col = AIR;                                 /* caves */
                        continue;
                    }
                    r = hash3(x >> 1, y >> 1, z >> 1) & 1023;      /* ores, in little clumps */
                    if (r < 30 && (hash3(x, y, z) & 3))
                        *col = COAL;
                    else if (y > 20 && r < 40 && (hash3(x, y, z) & 1))
                        *col = GOLD;
                    else if (y > 24 && r < 46)
                        *col = CRYSTAL;
                }
            }
        }
}

static int block_at(int x, int y, int z)        /* for meshing: outside the world is air */
{
    if (x < 0 || z < 0 || x >= WX || z >= WZ || y < 0)
        return AIR;
    if (y >= WY)
        return BEDROCK;
    return world[y][z][x];
}

static int solid(int x, int y, int z)            /* for walking: the world's edge is a wall */
{
    if (y < 0)
        return 0;
    if (x < 0 || z < 0 || x >= WX || z >= WZ || y >= WY)
        return 1;
    return world[y][z][x] != AIR;
}

static void mesh_chunk(int c)
{
    int x0 = (c % NCX) * CHK, z0 = (c / NCX) * CHK, d, x, y, z, b, n = 0;
    unsigned short *out = cface[c];

    for (d = 0; d < 6; d++) {
        cstart[c][d] = n;
        for (y = 0; y < WY; y++)
            for (z = z0; z < z0 + CHK; z++)
                for (x = x0; x < x0 + CHK; x++) {
                    b = world[y][z][x];
                    if (b == AIR || block_at(x + ndx[d], y + ndy[d], z + ndz[d]) != AIR)
                        continue;
                    if (n < CHUNK_CAP)
                        out[n] = (x & 7) | (z & 7) << 3 | y << 6 |
                                 block_tile[b][d == 2 ? 0 : d == 3 ? 2 : 1] << 11;
                    n++;
                }
    }
    cstart[c][6] = n < CHUNK_CAP ? n : CHUNK_CAP;
    if (n > max_faces)
        max_faces = n;
}

static void mesh_all(void)
{
    int c;

    for (c = 0; c < NCHUNK; c++)
        mesh_chunk(c);
}

static void set_block(int x, int y, int z, int b)
{
    int cx = x / CHK, cz = z / CHK;

    world[y][z][x] = b;
    dirty = 1;
    mesh_chunk(cz * NCX + cx);
    if (x % CHK == 0 && cx > 0) mesh_chunk(cz * NCX + cx - 1);
    if (x % CHK == CHK - 1 && cx < NCX - 1) mesh_chunk(cz * NCX + cx + 1);
    if (z % CHK == 0 && cz > 0) mesh_chunk((cz - 1) * NCX + cx);
    if (z % CHK == CHK - 1 && cz < NCZ - 1) mesh_chunk((cz + 1) * NCX + cx);
}

static void spawn(void)
{
    int y;

    px = (WX / 2) * BS + BS / 2;
    pz = (WZ / 2) * BS + BS / 2;
    for (y = 0; y < WY && !solid(WX / 2, y, WZ / 2); y++)
        ;
    py = y * BS;
    vy = 0;
}

/* -------------------------------------------------------------------------------------- the player */

static int box_hits(int x, int y, int z)        /* the player's box with its feet at (x, y, z) */
{
    int x0 = (x - HW) >> SH, x1 = (x + HW - 1) >> SH, y0 = (y - PH) >> SH, y1 = (y - 1) >> SH;
    int z0 = (z - HW) >> SH, z1 = (z + HW - 1) >> SH, i, j, k;

    for (j = y0; j <= y1; j++)
        for (k = z0; k <= z1; k++)
            for (i = x0; i <= x1; i++)
                if (solid(i, j, k))
                    return 1;
    return 0;
}

static int move_axis(int *p, int d, int axis)   /* as far as possible, up to d; 1 if blocked */
{
    int s = d > 0 ? 1 : -1, step;

    while (d) {
        step = d > 16 || d < -16 ? 16 * s : d;
        if (box_hits(px + (axis == 0) * step, py + (axis == 1) * step, pz + (axis == 2) * step)) {
            if (step == s)
                return 1;
            d = step / 2 ? step / 2 : s;    /* closer, in smaller steps */
            continue;
        }
        *p += step;
        d -= step;
    }
    return 0;
}

static void player(void)
{
    int fwd = 0, side = 0, sy = isin1k(yaw), cy = icos1k(yaw), mx, mz;

    if (pad_held & PAD_LEFT) yaw -= TURN;
    if (pad_held & PAD_RIGHT) yaw += TURN;
    if (pad_held & PAD_L2 && pitch < 230) pitch += LOOK;
    if (pad_held & PAD_R2 && pitch > -230) pitch -= LOOK;
    if (pad_held & PAD_UP) fwd = 1;
    if (pad_held & PAD_DOWN) fwd = -1;
    if (pad_held & PAD_L1) side = -1;
    if (pad_held & PAD_R1) side = 1;
    mx = (fwd * sy + side * cy) * SPEED >> 12;
    mz = (fwd * cy - side * sy) * SPEED >> 12;
    if (mx) move_axis(&px, mx, 0);
    if (mz) move_axis(&pz, mz, 2);
    if (pad_pressed & PAD_SQUARE && on_ground)
        vy = JUMP;
    vy += GRAV;
    if (vy > VMAX)
        vy = VMAX;
    on_ground = 0;
    if (move_axis(&py, vy, 1)) {
        if (vy > 0)
            on_ground = 1;
        vy = 0;
    }
    if (py > WY * BS + 4 * BS)
        spawn();
    camx = px;
    camy = py - EYE;
    camz = pz;
}

/* the block under the crosshair, and the empty cell before it */
static int aim(int *hx, int *hy, int *hz, int *ex, int *ey, int *ez)
{
    int cp = icos1k(pitch), dx, dy, dz, x = camx, y = camy, z = camz, i, bx, by, bz;

    dx = (isin1k(yaw) * cp >> 12) * 12 >> 12;
    dy = -isin1k(pitch) * 12 >> 12;
    dz = (icos1k(yaw) * cp >> 12) * 12 >> 12;
    *ex = x >> SH; *ey = y >> SH; *ez = z >> SH;
    for (i = 0; i < REACH / 12; i++) {
        x += dx; y += dy; z += dz;
        bx = x >> SH; by = y >> SH; bz = z >> SH;
        if (bx == *ex && by == *ey && bz == *ez)
            continue;
        if (by >= 0 && solid(bx, by, bz) && bx >= 0 && bz >= 0 && bx < WX && bz < WZ && by < WY) {
            *hx = bx; *hy = by; *hz = bz;
            return 1;
        }
        *ex = bx; *ey = by; *ez = bz;
    }
    return 0;
}

/* ----------------------------------------------------------------------------------------- drawing */

static int corner(int idx, int lx, int ly, int lz)      /* a grid point's slot in this frame's batch */
{
    if (stamp[idx] != cur_stamp) {
        if (ncorner >= MAXC)
            return -1;
        stamp[idx] = cur_stamp;
        cslot[idx] = ncorner;
        verts[ncorner * 2] = VXY(lx * BS, ly * BS);
        verts[ncorner * 2 + 1] = lz * BS;
        ncorner++;
    }
    return cslot[idx];
}

/* gather the visible faces of the chunks around the camera, with their corners */
static void gather(void)
{
    int cbx = camx >> SH, cbz = camz >> SH, c, cx, cz, d, i, k, sl, x, y, z, base, x0, z0;
    unsigned short f, *list;

    if (++cur_stamp == 0) {
        for (i = 0; i < LN; i++)
            stamp[i] = 0;
        cur_stamp = 1;
    }
    ncorner = nface = nscan = nfacing = 0;
    ox = cbx - R;
    oz = cbz - R;
    for (cz = (cbz - R) / CHK - 1; cz <= (cbz + R) / CHK; cz++) {
        if (cz < 0 || cz >= NCZ)
            continue;
        for (cx = (cbx - R) / CHK - 1; cx <= (cbx + R) / CHK; cx++) {
            if (cx < 0 || cx >= NCX)
                continue;
            c = cz * NCX + cx;
            list = cface[c];
            x0 = cx * CHK;
            z0 = cz * CHK;
            for (d = 0; d < 6; d++) {
                /* a whole direction facing away: -x faces need the camera left of their plane... */
                if (d == 0 && camx >= (x0 + CHK - 1) * BS) continue;
                if (d == 1 && camx <= (x0 + 1) * BS) continue;
                if (d == 4 && camz >= (z0 + CHK - 1) * BS) continue;
                if (d == 5 && camz <= (z0 + 1) * BS) continue;
                nscan += cstart[c][d + 1] - cstart[c][d];
                for (i = cstart[c][d]; i < cstart[c][d + 1]; i++) {
                    f = list[i];
                    x = x0 + (f & 7); z = z0 + ((f >> 3) & 7); y = (f >> 6) & 31;
                    if (x < ox || x > ox + 2 * R || z < oz || z > oz + 2 * R)
                        continue;
                    switch (d) {                        /* facing the camera? */
                    case 0: if (camx >= x * BS) continue; break;
                    case 1: if (camx <= (x + 1) * BS) continue; break;
                    case 2: if (camy >= y * BS) continue; break;
                    case 3: if (camy <= (y + 1) * BS) continue; break;
                    case 4: if (camz >= z * BS) continue; break;
                    default: if (camz <= (z + 1) * BS) continue; break;
                    }
                    nfacing++;
                    if (nface >= MAXF)
                        return;
                    base = (y * LW + (z - oz)) * LW + (x - ox);
                    for (k = 0; k < 4; k++) {
                        sl = corner(base + corner_delta[d][k], x - ox + corner_off[d][k][0],
                                    y + corner_off[d][k][1], z - oz + corner_off[d][k][2]);
                        if (sl < 0)
                            return;
                        fslot[nface][k] = sl;
                    }
                    ftile[nface] = (f >> 11) & 15;
                    fshade[nface] = dir_shade[d];
                    nface++;
                }
            }
        }
    }
}

static u32 shade_rgb(int sh, u32 z)
{
    int c = sh * fog[z < 4096 ? z >> 3 : 511] >> 8;

    return (u32)c << 16 | (u32)c << 8 | (u32)(c - (c >> 3));    /* a cold tint: a little less red */
}

#define OFF(p)  ((u32)(SX(p) + 1000) > 2000 || (u32)(SY(p) + 1000) > 2000)

/* A face near the camera with a corner behind it (or off the GTE's range): cut it into 4 x 4 and project
   the 25 points, drawing the pieces whose corners are all fine. Most of such a face is usually in view. */
#define SUB     4
#define SPLIT_R (6 * BS)
static u32 sub_v[27 * 2], sub_xy[27], sub_z[27];
static int nsplit;

static void quad(u32 *ot, int t, int sh, u32 a, u32 b, u32 c, u32 d, u32 za, u32 zb, u32 zc, u32 zd,
                 int u0, int v0, int u1, int v1)
{
    int zi = (za + zb + zc + zd) >> 4, uv = t * 16;
    u32 *p;

    if (zi >= OT_N)
        zi = OT_N - 1;
    p = prim_ot(ot, zi, 12);
    p[0] = 0x3C000000 | shade_rgb(sh, za);
    p[1] = a;
    p[2] = (u32)((CLUT_X / 16 + t) | CLUT_Y << 6) << 16 | v0 << 8 | (uv + u0);
    p[3] = shade_rgb(sh, zb);
    p[4] = b;
    p[5] = (u32)TPAGE << 16 | v0 << 8 | (uv + u1);
    p[6] = shade_rgb(sh, zc);
    p[7] = c;
    p[8] = v1 << 8 | (uv + u0);
    p[9] = shade_rgb(sh, zd);
    p[10] = d;
    p[11] = v1 << 8 | (uv + u1);
}

static void split(u32 *ot, int f)
{
    int s0 = fslot[f][0], s1 = fslot[f][1], s2 = fslot[f][2], i, j, k, n;
    int x0 = SX(verts[s0 * 2]), y0 = SY(verts[s0 * 2]), z0 = verts[s0 * 2 + 1];
    int ux = SX(verts[s1 * 2]) - x0, uy = SY(verts[s1 * 2]) - y0, uz = (int)verts[s1 * 2 + 1] - z0;
    int vx = SX(verts[s2 * 2]) - x0, vy = SY(verts[s2 * 2]) - y0, vz = (int)verts[s2 * 2 + 1] - z0;
    int cx = x0 + (ux + vx) / 2 - (camx - ox * BS), cy = y0 + (uy + vy) / 2 - camy;
    int cz = z0 + (uz + vz) / 2 - (camz - oz * BS);

    int dot, lat, rx, ry, rz;

    if (cx < -SPLIT_R || cx > SPLIT_R || cy < -SPLIT_R || cy > SPLIT_R || cz < -SPLIT_R || cz > SPLIT_R)
        return;                                     /* far off: out of view anyway */
    dot = (cx * view_fx + cy * view_fy + cz * view_fz) >> 12;
    if (dot < -BS)
        return;                                     /* behind the camera */
    lat = (cx * view_cy - cz * view_sy) >> 12;
    if ((lat < 0 ? -lat : lat) > dot * 3 / 2 + BS)
        return;                                     /* well off to the side */
    n = 0;
    ux >>= 2; uy >>= 2; uz >>= 2; vx >>= 2; vy >>= 2; vz >>= 2;     /* SUB = 4: faces are BS apart, exact */
    for (j = 0, rx = x0, ry = y0, rz = z0; j <= SUB; j++, rx += vx, ry += vy, rz += vz)
        for (i = 0; i <= SUB; i++, n++) {
            sub_v[n * 2] = VXY(rx + ux * i, ry + uy * i);
            sub_v[n * 2 + 1] = rz + uz * i;
        }
    sub_v[50] = sub_v[51] = sub_v[52] = sub_v[53] = 0;
    gte_rtpt(sub_v, sub_xy, sub_z, 27);
    for (j = 0; j < SUB; j++)
        for (i = 0; i < SUB; i++) {
            k = j * (SUB + 1) + i;
            if (sub_z[k] < NEAR || sub_z[k + 1] < NEAR || sub_z[k + SUB + 1] < NEAR || sub_z[k + SUB + 2] < NEAR)
                continue;
            if (OFF(sub_xy[k]) || OFF(sub_xy[k + 1]) || OFF(sub_xy[k + SUB + 1]) || OFF(sub_xy[k + SUB + 2]) ||
                too_big(sub_xy[k], sub_xy[k + 1], sub_xy[k + SUB + 1], sub_xy[k + SUB + 2]))
                continue;
            quad(ot, ftile[f], fshade[f], sub_xy[k], sub_xy[k + 1], sub_xy[k + SUB + 1], sub_xy[k + SUB + 2],
                 sub_z[k], sub_z[k + 1], sub_z[k + SUB + 1], sub_z[k + SUB + 2],
                 i * 4, j * 4, i * 4 + 4 - (i == SUB - 1), j * 4 + 4 - (j == SUB - 1));
        }
    nsplit++;
}

static int too_big(u32 a, u32 b, u32 c, u32 d)
{
    int x0 = SX(a), x1 = x0, y0 = SY(a), y1 = y0, v;

    v = SX(b); if (v < x0) x0 = v; if (v > x1) x1 = v;
    v = SX(c); if (v < x0) x0 = v; if (v > x1) x1 = v;
    v = SX(d); if (v < x0) x0 = v; if (v > x1) x1 = v;
    v = SY(b); if (v < y0) y0 = v; if (v > y1) y1 = v;
    v = SY(c); if (v < y0) y0 = v; if (v > y1) y1 = v;
    v = SY(d); if (v < y0) y0 = v; if (v > y1) y1 = v;
    return x1 - x0 > 1000 || y1 - y0 > 500;
}

static int emit(u32 *ot)
{
    int i, drawn = 0;
    u32 a, b, c, d, za, zb, zc, zd;

    for (i = 0; i < nface; i++) {
        za = psz[fslot[i][0]]; zb = psz[fslot[i][1]]; zc = psz[fslot[i][2]]; zd = psz[fslot[i][3]];
        a = psxy[fslot[i][0]]; b = psxy[fslot[i][1]]; c = psxy[fslot[i][2]]; d = psxy[fslot[i][3]];
        /* a corner behind the camera, or clamped (the GTE clamps screen positions to -1024..1023) */
        /* ...or bigger on screen than the GPU draws (1023 x 511: it silently drops larger ones) */
        if (za < NEAR || zb < NEAR || zc < NEAR || zd < NEAR || OFF(a) || OFF(b) || OFF(c) || OFF(d) ||
            too_big(a, b, c, d)) {
            if (za >= NEAR || zb >= NEAR || zc >= NEAR || zd >= NEAR)
                split(ot, i);                       /* part of it is in front of the camera */
            continue;
        }
        if ((SX(a) < 0 && SX(b) < 0 && SX(c) < 0 && SX(d) < 0) ||
            (SX(a) >= SCREEN_W && SX(b) >= SCREEN_W && SX(c) >= SCREEN_W && SX(d) >= SCREEN_W) ||
            (SY(a) < 0 && SY(b) < 0 && SY(c) < 0 && SY(d) < 0) ||
            (SY(a) >= SCREEN_H && SY(b) >= SCREEN_H && SY(c) >= SCREEN_H && SY(d) >= SCREEN_H))
            continue;
        quad(ot, ftile[i], fshade[i], a, b, c, d, za, zb, zc, zd, 0, 0, 15, 15);
        drawn++;
    }
    return drawn;
}

/* the aimed block's twelve edges, over everything */
static void outline(int hx, int hy, int hz, int slots_at)
{
    static int edge[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
    int e, k;
    u32 *p, a, b;

    for (k = 0; k < 8; k++)
        if (psz[slots_at + k] < NEAR)
            return;
    for (e = 0; e < 12; e++) {
        a = psxy[slots_at + edge[e][0]];
        b = psxy[slots_at + edge[e][1]];
        p = prim(3);
        if (!p)
            return;
        p[0] = 0x40000000 | RGB(230, 245, 255);
        p[1] = a;
        p[2] = b;
    }
    (void)hx; (void)hy; (void)hz;
}

static void setup_camera(void)
{
    int sy = isin1k(yaw), cy = icos1k(yaw), sp = isin1k(pitch), cp = icos1k(pitch);
    int ry[9], rx[9], m[9], tx, ty, tz;

    view_fx = sy * cp >> 12; view_fy = -sp; view_fz = cy * cp >> 12; view_sy = sy; view_cy = cy;
    ry[0] = cy; ry[1] = 0; ry[2] = -sy; ry[3] = 0; ry[4] = 4096; ry[5] = 0; ry[6] = sy; ry[7] = 0; ry[8] = cy;
    rx[0] = 4096; rx[1] = 0; rx[2] = 0; rx[3] = 0; rx[4] = cp; rx[5] = sp; rx[6] = 0; rx[7] = -sp; rx[8] = cp;
    mat_mul(rx, ry, m);                         /* world -> camera: Rx(-pitch) Ry(-yaw) */
    tx = ox * BS - camx;                        /* the corner cache's origin, relative to the eye */
    ty = -camy;
    tz = oz * BS - camz;
    gte_matrix(m, (m[0] * tx + m[1] * ty + m[2] * tz) >> 12, (m[3] * tx + m[4] * ty + m[5] * tz) >> 12,
               (m[6] * tx + m[7] * ty + m[8] * tz) >> 12);
}

/* --------------------------------------------------------------------------------------------- HUD */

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

static void splash(char *what)
{
    frame_begin(RGB(4, 6, 16));
    text_outline(100, 100, "FROSTDELVE", 2, RGB(255, 255, 255), RGB(150, 210, 255), RGB(10, 20, 60), 0, 0);
    text(112, 130, what, 1, RGB(170, 190, 220), RGB(120, 140, 180), BLEND_NONE);
    frame_end();
    frame_end();                                /* pipelined: the one after shows it */
}

static void new_world(u32 s)
{
    u32 t0, t1;

    seed = s;
    max_faces = 0;
    splash("CARVING THE WORLD");
    t0 = HBLANKS();
    generate();
    t1 = HBLANKS();
    mesh_all();
    spawn();
    dirty = 1;
    yaw = 128;
    pitch = -40;
    player();
    printf("Frostdelve: world %d: generated in %d ms, meshed in %d ms, %d faces in the fullest chunk\n", (int)seed,
           (int)(((t1 - t0) & 0xFFFF) * 1000 / 15734), (int)(((HBLANKS() - t1) & 0xFFFF) * 1000 / 15734), max_faces);
}

int main(void)
{
    int d, k, i, hud = 1, hit, hx = 0, hy = 0, hz = 0, ex = 0, ey = 0, ez = 0, sel = 0, drawn = 0, hl;
    u32 *ot, t0, t1;
    char line[64], *s;

    gpu_init();
    gpu_pipeline(1);
    gpu_frame_interval(2);                      /* a steady 30 fps */
    pad_init();
    gte_on();
    gte_set_screen(SCREEN_W / 2 << 16, SCREEN_H / 2 << 16, 170);
    upload(TEX_X, 0, 64, 16, tile_strip);
    upload(CLUT_X, CLUT_Y, 256, 1, tile_cluts);
    for (d = 0; d < 6; d++)
        for (k = 0; k < 4; k++)
            corner_delta[d][k] = (corner_off[d][k][1] * LW + corner_off[d][k][2]) * LW + corner_off[d][k][0];
    for (i = 0; i < 512; i++)
        fog[i] = i * 8 < FOG0 ? 256 : i * 8 > FOG1 ? 0 : (FOG1 - i * 8) * 256 / (FOG1 - FOG0);
    new_world(1225);

    for (;;) {
        pad_poll();
        pad_held |= host_pad;
        pad_pressed |= host_pad & ~host_prev;
        host_prev = host_pad;
        if (pad_pressed & PAD_START)
            hud ^= 1;
        if (pad_pressed & PAD_SELECT)
            new_world(HBLANKS() * 2654435761 >> 16);
        if (pad_pressed & PAD_TRIANGLE)
            sel = (sel + 1) % NPLACE;
        player();
        hit = aim(&hx, &hy, &hz, &ex, &ey, &ez);
        if (hit && pad_pressed & PAD_CROSS && world[hy][hz][hx] != BEDROCK)
            set_block(hx, hy, hz, AIR);
        if (hit && pad_pressed & PAD_CIRCLE && ey >= 0 && ey < WY && ex >= 0 && ex < WX && ez >= 0 && ez < WZ) {
            world[ey][ez][ex] = placeable[sel];
            if (box_hits(px, py, pz))
                world[ey][ez][ex] = AIR;            /* not inside the player */
            else
                set_block(ex, ey, ez, placeable[sel]);
            hit = aim(&hx, &hy, &hz, &ex, &ey, &ez);
        }

        t0 = HBLANKS();
        if (dirty || camx >> SH != built_x || camy >> SH != built_y || camz >> SH != built_z) {
            gather();                               /* only when the camera changes block */
            gathered = ncorner;
            built_x = camx >> SH; built_y = camy >> SH; built_z = camz >> SH;
            dirty = 0;
        }
        ncorner = gathered;
        hl = -1;
        if (hit && ncorner + 8 <= MAXC) {           /* the outline's corners join the batch */
            hl = ncorner;
            for (k = 0; k < 8; k++) {
                verts[ncorner * 2] = VXY((hx - ox + (k & 1)) * BS, (hy + (k >> 1 & 1)) * BS);
                verts[ncorner * 2 + 1] = (hz - oz + (k >> 2)) * BS;
                ncorner++;
            }
        }
        while (ncorner % 3) {                       /* RTPT takes three */
            verts[ncorner * 2] = 0;
            verts[ncorner * 2 + 1] = 0;
            ncorner++;
        }
        setup_camera();
        gte_rtpt(verts, psxy, psz, ncorner);
        t1 = HBLANKS();

        ot = ots[frame_count & 1];
        frame_begin(RGB(5, 7, 18));
        ot_clear(ot, OT_N);
        nsplit = 0;
        drawn = emit(ot);
        ot_draw(ot, OT_N);
        if (hl >= 0)
            outline(hx, hy, hz, hl);
        rect(SCREEN_W / 2 - 4, SCREEN_H / 2, 9, 1, RGB(255, 255, 255), BLEND_NONE);
        rect(SCREEN_W / 2, SCREEN_H / 2 - 4, 1, 9, RGB(255, 255, 255), BLEND_NONE);
        if (hud) {
            rect(0, 0, SCREEN_W, 46, RGB(0, 0, 0), BLEND_HALF);             /* bands to read the text on */
            rect(0, SCREEN_H - 36, SCREEN_W, 36, RGB(0, 0, 0), BLEND_HALF);
            text_outline(8, 6, "FROSTDELVE", 1, RGB(255, 255, 255), RGB(150, 210, 255), RGB(10, 20, 60), 0, 0);
            s = cat(line, "SEED ");
            num(s, (int)seed);
            text(8, 20, line, 1, RGB(160, 180, 210), RGB(110, 130, 170), BLEND_NONE);
            s = cat(line, "SCAN ");
            s = num(s, nscan);
            s = cat(s, " FACING ");
            s = num(s, nfacing);
            s = cat(s, " SPLIT ");
            s = num(s, nsplit);
            s = cat(s, " PROJ+GATHER ");
            num(s, ((t1 - t0) & 0xFFFF) * 100 / 263);
            text(8, 32, line, 1, RGB(160, 180, 210), RGB(110, 130, 170), BLEND_NONE);
            s = cat(line, "BLOCK: ");
            cat(s, block_name[placeable[sel]]);
            text(8, SCREEN_H - 32, line, 1, RGB(220, 235, 255), RGB(150, 180, 220), BLEND_NONE);
            s = cat(line, "FACES ");
            s = num(s, drawn);
            s = cat(s, "  CORNERS ");
            s = num(s, ncorner);
            s = cat(s, "  CPU ");
            s = num(s, ((HBLANKS() - t0) & 0xFFFF) * 100 / 263);
            s = cat(s, "%  ");
            s = num(s, frame_flip_lines ? (15734 + frame_flip_lines / 2) / frame_flip_lines : 0);
            cat(s, " FPS");
            text(8, SCREEN_H - 18, line, 1, RGB(150, 170, 200), RGB(100, 120, 160), BLEND_NONE);
        }
        frame_end();
    }
    return 0;
}
