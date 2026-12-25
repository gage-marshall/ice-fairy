/*
 * Frostdelve: a voxel mining game under a polar night (tools/psxapp.py run frostdelve).
 *
 * The world is endless and 32 deep, generated from a seed, in four biomes: tundra (rolling snow fields,
 * frozen ponds), taiga (spruces), the frozen sea (pressure ridges, icebergs) and glaciers (blue ice under
 * drifts, crevasses); below them caves, coal, gold and frost crystals. Round the spawn point it is all
 * tundra. Where a view gets heavy (a forest, a glacier's wall), the fog draws in, from 28 blocks to 18 at
 * most, and goes back out when it can. Around the eye, a window of 8 x 8 chunks (8 x 8 columns each, 64 x 64 blocks)
 * is kept in a ring: a chunk's slot is its position mod 8, so as the window follows you, the chunks
 * leaving it give their slots to the ones arriving. Background jobs generate those (a slice at a time)
 * and mesh them, nearest first, in what time each frame leaves over. Corners are relative to the
 * window's corner (a floating origin), so they always fit the GTE's 16 bits; when the window moves, the
 * cached corners move with it.
 *   - Chunks are meshed in units of 8 x 8 x 8 blocks: each keeps its exposed faces, sorted by direction,
 *     and re-meshes when a block in it changes. A chunk not loaded counts as solid, so the window's edge
 *     shows no walls; a neighbour that arrives later re-meshes it in the background. A job starts only
 *     if it should fit the frame (by what that kind took lately): generating a row of a chunk takes up
 *     to about 120 scanlines (with its trees), meshing a unit 128.
 *   - Edits are kept for 8,192 blocks, within 32,767 blocks of the spawn point.
 *   - Each unit also keeps the faces that face the camera, with their corners.
 *     Which faces those are depends only on the camera's block clamped to the unit's span, so moving
 *     re-picks just the units it moved within: a job queue does those, nearest first, within a
 *     scanline budget, while a stale unit keeps drawing its old pick.
 *   - Units 12 blocks away and more use their faces greedily merged instead (up to 4 x 4 blocks of one
 *     tile, repeated by the GPU's texture window): about a third fewer corners, so the view reaches 28
 *     blocks at 30 fps. Near units keep one face per block: a merged face near the eye would warp, and
 *     sort wrongly against what stands on it.
 *   - Every frame the units in range are culled against the view; the GTE projects the corners of the
 *     rest (RTPT, three at a time). Corners are in world units, so all share one transform.
 *   - Each face becomes a textured gouraud quad, shaded by its direction and faded by depth, sorted into
 *     an ordering table and drawn by DMA, pipelined with the next frame's work. Faces crossing the
 *     camera plane are cut into 4 x 4 pieces.
 *
 * Run from the host (psxapp.py run frostdelve --serve), the world is kept on it (psx/sdk/host.h) as a seed
 * and an edit log, the format a memory card will take: last-world holds the seed, world-SEED.blocks every
 * block mined or placed (8 bytes each, appended as it happens), world-SEED.player where you stood. The
 * edits stay in memory too, so a chunk generated again gets them. Without a host the game is the same,
 * unsaved. (world-SEED.edits, the 64 x 64 world's log, is converted the first time.)
 *
 * Pad (digital is fine): up/down walk, left/right turn, L1/R1 strafe, L2/R2 look up/down, SQUARE jump,
 * X mine, O place, TRIANGLE next block, SELECT new world, START hide the HUD.
 */
#include "psx.h"
#include "assets.h"

#define WX      64                  /* the window of loaded chunks: a ring, 64 x 64 blocks */
#define WZ      64
#define WY      32
#define BS      128                 /* a block, in GTE units (and world units) */
#define SH      7                   /* log2(BS) */
#define R       28                  /* view radius, blocks, at most (the window keeps this much round you) */
#define RMIN    18                  /* and at least: heavy views draw the fog in, as far as this */
#define CHK     8                   /* chunk: 8 x 8 columns, full height */
#define NCX     (WX / CHK)
#define NCZ     (WZ / CHK)
#define NCHUNK  (NCX * NCZ)
#define NU      (NCHUNK * 4)        /* units, what is meshed and culled: a chunk's slices of 8 x 8 x 8 */
#define UNIT_CAP 512                /* faces a unit can hold (natural terrain: about 210 at most) */
#define GCAP    256                 /* merged faces a unit can hold, for drawing it far away */
#define MERGE   4                   /* a merged face: at most 4 x 4 blocks */
#define LODD    12                  /* a unit this far (blocks, eye to its centre) draws merged faces */
#define MAXC    24570               /* corners cached for all units (unit-local, padded to threes) */
#define MAXF    12000               /* faces cached for all units */
#define MAXP    4800                /* corners projected in a frame */
#define BUDGET  60                  /* at most, scanlines a frame for refreshing units (of 526 at 30 fps) */
#define FRAME_LINES 500             /* what a 30 fps frame may use, of 526, leaving some slack */
#define URAD    900                 /* a unit's bounding sphere: half its diagonal, 4 * BS * sqrt(3) */
#define OT_N    1024
#define NEAR    86                  /* RTPT's divide saturates below H / 2 (85): nearer corners are wrong */
#define SNEAR   16                  /* split pieces are projected in C, exactly, down to this */
#define FOG0    (6 * BS)
#define FOG1    (view_r * BS - 64)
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

enum { AIR, STONE, DIRT, SNOWY, ICE, COAL, GOLD, CRYSTAL, BEDROCK, BRICK, SNOW, BLUE_ICE, LOG, NEEDLES, NBLOCK };

static char *block_name[NBLOCK] = { "AIR", "STONE", "DIRT", "SNOWY DIRT", "ICE", "COAL ORE", "GOLD ORE",
                                    "FROST CRYSTAL", "BEDROCK", "SNOW BRICK", "SNOW", "GLACIER ICE", "SPRUCE LOG",
                                    "SPRUCE NEEDLES" };
/* tiles: top, sides, bottom */
static unsigned char block_tile[NBLOCK][3] = {
    { 0, 0, 0 }, { TILE_STONE, TILE_STONE, TILE_STONE }, { TILE_DIRT, TILE_DIRT, TILE_DIRT },
    { TILE_SNOW, TILE_SNOW_SIDE, TILE_DIRT }, { TILE_ICE, TILE_ICE, TILE_ICE },
    { TILE_COAL, TILE_COAL, TILE_COAL }, { TILE_GOLD, TILE_GOLD, TILE_GOLD },
    { TILE_CRYSTAL, TILE_CRYSTAL, TILE_CRYSTAL }, { TILE_BEDROCK, TILE_BEDROCK, TILE_BEDROCK },
    { TILE_BRICK, TILE_BRICK, TILE_BRICK }, { TILE_SNOW, TILE_SNOW, TILE_SNOW },
    { TILE_BLUE_ICE, TILE_BLUE_ICE, TILE_BLUE_ICE }, { TILE_LOG_TOP, TILE_LOG_SIDE, TILE_LOG_TOP },
    { TILE_NEEDLES, TILE_NEEDLES, TILE_NEEDLES },
};
static int placeable[] = { STONE, DIRT, SNOW, ICE, BLUE_ICE, BRICK, LOG, NEEDLES, CRYSTAL, GOLD };
#define NPLACE 10

enum { B_TUNDRA, B_SEA, B_GLACIER, B_TAIGA };
static char *biome_name[] = { "TUNDRA", "FROZEN SEA", "GLACIER", "TAIGA" };

/* directions: -x +x -y(top: y grows downward) +y(bottom) -z +z */
static int ndx[6] = { -1, 1, 0, 0, 0, 0 }, ndy[6] = { 0, 0, -1, 1, 0, 0 }, ndz[6] = { 0, 0, 0, 0, -1, 1 };
static unsigned char dir_class[6] = { 0, 0, 1, 2, 3, 3 };    /* shade: sides x, top, bottom, sides z */
/* each direction's four corners, (u,v) = (0,0) (1,0) (0,1) (1,1), as grid offsets x, y, z */
static signed char corner_off[6][4][3] = {
    { {0,0,0}, {0,0,1}, {0,1,0}, {0,1,1} }, { {1,0,0}, {1,0,1}, {1,1,0}, {1,1,1} },
    { {0,0,0}, {1,0,0}, {0,0,1}, {1,0,1} }, { {0,1,0}, {1,1,0}, {0,1,1}, {1,1,1} },
    { {0,0,0}, {1,0,0}, {0,1,0}, {1,1,0} }, { {0,0,1}, {1,0,1}, {0,1,1}, {1,1,1} },
};

static unsigned char world[WY][WZ][WX];             /* the ring: by global position & 63 (W()) */

/* each unit's exposed faces, by direction: x & 7 | (z & 7) << 3 | y << 6 | tile << 11 */
static unsigned short uface[NU][UNIT_CAP], ustart[NU][7];
/* The same faces greedily merged (up to MERGE x MERGE of one tile in one plane), for units at LODD blocks and
   beyond: far fewer faces and corners, each repeating its tile through the GPU's texture window. Only far,
   where a merged face is small on screen: near, its affine warp shows, and its one depth for sorting is
   wrong by up to two blocks (a block standing on it, a cave just under it). gstart[u][6] == 0xFFFF: too
   many to hold, so the unit always draws its own faces. */
static u32 gface[NU][GCAP];
static unsigned short gstart[NU][7];
static unsigned char ulod[NU];              /* what its current pick drew: 1 merged */
static unsigned char uax[6] = { 2, 2, 0, 0, 0, 0 }, vax[6] = { 1, 1, 2, 2, 1, 1 };  /* a face's u, v axes */
static int max_faces;
static unsigned char col_h[WZ][WX];                 /* each column's first solid block from the top (ring) */
static unsigned char chunk_deep[NCHUNK];            /* the deepest of those in a chunk and a block round it */

/* The ring: slot c holds chunk (slot_cx, slot_cz), the one in the window whose position mod 8 is c's. */
#define SLOT(cx, cz)    (((cz) & 7) << 3 | ((cx) & 7))
#define CX0(c)  (slot_cx[c] * CHK)                  /* a slot's chunk: its first block */
#define CZ0(c)  (slot_cz[c] * CHK)
#define W(x, y, z)  world[y][(z) & 63][(x) & 63]   /* a block, by global position (loaded ones only) */
#define OX      (wcx0 * CHK)                        /* the floating origin: corners are relative to it */
#define OZ      (wcz0 * CHK)
static short slot_cx[NCHUNK], slot_cz[NCHUNK];
static unsigned char slot_rows[NCHUNK];     /* generation: rows of columns done (1 a job); 9 = loaded */
static unsigned char slot_mesh[NCHUNK];     /* its units meshed, of 4 */
static unsigned char slot_dirty[NCHUNK];    /* units to re-mesh: a neighbour arrived after they were meshed */
static int wcx0, wcz0, have_window;         /* the window's first chunk */
static int jobs_left;
static int job_est[3] = { 60, 60, 60 };     /* scanlines a job of each kind (generate, mesh, re-mesh) takes */
int job_max[3], job_count[3];               /* for the host */
static u32 job_lines;                       /* all jobs' scanlines (each is short, so this does not wrap) */

/* Edits, kept in memory as well as on the host: a chunk generated again (it left the window and came
   back) gets them. */
#define MAXEDIT 8192
static short ed_x[MAXEDIT], ed_z[MAXEDIT];
static unsigned char ed_y[MAXEDIT], ed_b[MAXEDIT];
static int n_edits;

/* each unit's faces that face the camera, with their corners, picked for the camera's block clamped to
   the unit's span (ukey): moving elsewhere cannot change which of them face it. Kept in one arena. */
static short ukey[NU][3];
static unsigned short ucs[NU], ucn[NU], ufs[NU], ufn[NU];
static unsigned char uhas[NU];
static int ctail, ftail;
static u32 cverts[MAXC * 2];
static unsigned short fslot[MAXF][4];               /* the unit's own corner numbers */
static unsigned char ftile[MAXF], fshade[MAXF], fwh[MAXF];    /* fwh: merged size, (w - 1) | (h - 1) << 4 */
static unsigned short lstamp[9 * 9 * 9], lslot[9 * 9 * 9], lcur;

static u32 psxy[MAXP + 16], psz[MAXP + 16];
static int cam_m[9], cam_tr[3];          /* the GTE's rotation and translation */
static u32 ots[2][OT_N];
static unsigned short fog[512];     /* by sz >> 3: 0..256 (256 does not fit a char) */

static u32 seed;
unsigned short host_pad;            /* buttons the host holds down (a test hook: poke it) */
static unsigned short host_prev;
static int camx, camy, camz, yaw, pitch;        /* the eye, world units; angles in 1024ths of a turn */
static int px, py, pz, vy, on_ground;           /* the player's feet */
static int view_fx, view_fy, view_fz, view_sy, view_cy;     /* this frame's view direction, 4096 long */
static int n_inrange, n_drawn_units, n_stale, n_picked, n_projected, n_buried;
static int stat_work;                           /* the last frame's work, scanlines (for the host) */
static int view_r = R;                          /* the view radius now, blocks */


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

/* 3D value noise from a precomputed lattice (hashing every cell took seconds): lat holds a chunk's values
   at grid points (gx, gy, gz) of spacing 1 << sh, (CHK >> sh) + 2 by (WY >> sh) + 2 by (CHK >> sh) + 2,
   hashed from global grid positions so chunks meet seamlessly */
#define LN(sh)  ((CHK >> (sh)) + 2)
static unsigned char lat_a[LN(3) * ((WY >> 3) + 2) * LN(3)], lat_b[LN(2) * ((WY >> 2) + 2) * LN(2)];

static void lattice(unsigned char *lat, int sh, int salt, int x0, int z0)
{
    int n = LN(sh), ny = (WY >> sh) + 2, gx = x0 >> sh, gz = z0 >> sh, x, y, z;

    for (y = 0; y < ny; y++)
        for (z = 0; z < n; z++)
            for (x = 0; x < n; x++)
                lat[(y * n + z) * n + x] = hash3(gx + x + salt, y, gz + z) & 255;
}

static int noise3(unsigned char *lat, int x, int y, int z, int sh)      /* x, z: within the chunk */
{
    int n = LN(sh), m = (1 << sh) - 1, fx, fy, fz, k, v[2];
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

/* The biomes come from two broad noises: elevation (frozen sea low, tundra and taiga between, glacier
   high) and moisture (taiga where wet). Heights blend across the edges, so the land slopes down to the
   sea ice and up onto the glacier. Round the spawn point it is all tundra, as the first world was. */
#define SEA_E   100                 /* elevation below: frozen sea */
#define GLA_E   165                 /* above: glacier */
#define TAI_M   145                 /* moisture above: taiga */

static int clamp256(int v) { return v < 0 ? 0 : v > 256 ? 256 : v; }

/* column (x, z): its biome; its surface (the first solid y); *cut: blocks carved below it (a crevasse);
   *berg: the iceberg's height above the sea ice, if one stands there */
static int surface(int x, int z, int *h, int *cut, int *berg)
{
    int n4 = noise2(x, z, 4, 1), n2 = noise2(x, z, 2, 2), e, m, d, k, sw, gw, ht, r, bx, bz, bc, rad;
    u32 hb;

    ht = 9 + (n4 * 6 + n2 * 2) / 256;                       /* the tundra's: 9..16 */
    e = (noise2(x, z, 7, 7) * 3 + noise2(x, z, 5, 11)) >> 2;
    m = noise2(x, z, 6, 8);
    d = x - 32 < 0 ? 32 - x : x - 32;
    k = z - 32 < 0 ? 32 - z : z - 32;
    d = d > k ? d : k;
    k = d < 48 ? 0 : d > 112 ? 256 : (d - 48) * 4;         /* home: tundra, fading out from 48 blocks */
    e = 135 + ((e - 135) * k >> 8);
    m = 100 + ((m - 100) * k >> 8);
    sw = smooth8(clamp256((SEA_E + 20 - e) * 256 / 20));   /* down to the sea, over 20 of elevation */
    gw = smooth8(clamp256((e - (GLA_E - 15)) * 256 / 15)); /* up onto the glacier */
    *h = ht + ((16 - ht) * sw >> 8) + ((5 + n4 / 192 - ht) * gw >> 8);    /* the glacier's top: 5..6, flat */
    *cut = *berg = 0;
    if (e < SEA_E) {
        r = noise2(x, z, 3, 10) - 128;                      /* pressure ridges: where a noise crosses */
        r = r < 0 ? -r : r;
        if (r < 6)
            *h -= 1 + (r < 2);
        if (e < SEA_E - 12) {                               /* icebergs: one a 32-block cell, maybe */
            bx = x >> 5; bz = z >> 5;
            hb = hash3(bx, 55, bz);
            if ((hb & 3) == 0) {
                bc = (bx << 5) + 8 + (hb >> 4 & 15);
                k = (bz << 5) + 8 + (hb >> 8 & 15);
                rad = 2 + (hb >> 12 & 3);
                d = (x - bc) * (x - bc) + (z - k) * (z - k);
                if (d < rad * rad + rad) {
                    *berg = 2 + (rad * rad + rad - d) * 6 / (rad * rad + rad) + (hash3(x, 56, z) & 1);
                    *h = 16 - *berg;
                }
            }
        }
        return B_SEA;
    }
    if (e > GLA_E) {
        r = noise2(x, z, 3, 9) - 128;                       /* crevasses: narrow, winding */
        r = r < 0 ? -r : r;
        if (r < 5)
            *cut = 9 - r;
        return B_GLACIER;
    }
    return m > TAI_M ? B_TAIGA : B_TUNDRA;
}

/* the spruces whose needles reach rows z0 + r0 .. z0 + r1 - 1 of the chunk at x0: one may stand in each
   8 x 8 cell (nine in ten do), anywhere but its edge, if that is taiga */
static void trees(int x0, int z0, int r0, int r1)
{
    int cx, cz, tx, tz, h, cut, berg, n, i, t, r, dx, dz, y, x, z;
    u32 hb;

    for (cz = (z0 + r0 - 3) >> 3; cz <= (z0 + r1 + 2) >> 3; cz++)
        for (cx = (x0 - 3) >> 3; cx <= (x0 + CHK + 2) >> 3; cx++) {
            hb = hash3(cx, 77, cz);
            tx = (cx << 3) + 1 + (hb >> 8 & 7) % 6;
            tz = (cz << 3) + 1 + (hb >> 11 & 7) % 6;
            if ((hb & 255) > 230 || surface(tx, tz, &h, &cut, &berg) != B_TAIGA || h >= 15)
                continue;
            n = 4 + (hb >> 14 & 3);                         /* trunk height: 4..7 */
            for (z = tz - 2; z <= tz + 2; z++) {
                if (z < z0 + r0 || z >= z0 + r1)
                    continue;
                for (x = tx - 2; x <= tx + 2; x++) {
                    if (x < x0 || x >= x0 + CHK)
                        continue;
                    dx = x - tx < 0 ? tx - x : x - tx;
                    dz = z - tz < 0 ? tz - z : z - tz;
                    for (i = 1; i <= n + 1; i++) {          /* i blocks above the ground */
                        y = h - i;
                        if (y < 0)
                            break;
                        if (!dx && !dz && i <= n) {
                            W(x, y, z) = LOG;
                            continue;
                        }
                        if (i < 3)
                            continue;
                        t = n + 1 - i;                      /* from the top: a spruce's tiers */
                        r = t == 0 ? 0 : t >= 4 && !(t & 1) ? 2 : 1;      /* wide only low down */
                        if (dx <= r && dz <= r && !(dx == 2 && dz == 2) && W(x, y, z) == AIR)
                            W(x, y, z) = NEEDLES;
                    }
                }
            }
        }
}

/* rows z0 + r0 .. z0 + r1 - 1 of slot c's chunk */
static void gen_rows(int c, int r0, int r1)
{
    int x0 = CX0(c), z0 = CZ0(c), x, y, z, h, r, b, cut, berg, top, deep;
    unsigned char *col;

    lattice(lat_a, 3, 0, x0, z0);
    lattice(lat_b, 2, 99, x0, z0);
    for (z = z0 + r0; z < z0 + r1; z++)
        for (x = x0; x < x0 + CHK; x++) {
            b = surface(x, z, &h, &cut, &berg);
            top = b == B_SEA ? 17 : b == B_GLACIER ? h + 6 : h + 3;     /* the cover's last block */
            deep = b == B_SEA ? 19 : b == B_GLACIER ? h + 7 : h + 2;    /* caves below this */
            for (y = 0; y < WY; y++) {
                col = &W(x, y, z);
                if (y < h || (cut && y < h + cut))
                    *col = AIR;
                else if (b == B_SEA)
                    *col = berg && y < 16 ? (y == h ? SNOW : BLUE_ICE) : y <= top ? ICE : DIRT;
                else if (b == B_GLACIER && y <= top)
                    *col = y == h && noise2(x, z, 3, 12) > 140 ? SNOW : BLUE_ICE;   /* drifts on bare ice */
                else if (y == h)
                    *col = h >= 15 ? ICE : SNOWY;                  /* low ground: frozen ponds */
                else if (y <= top)
                    *col = h >= 15 && y == h + 1 ? ICE : DIRT;
                if (y < h || (cut && y < h + cut) || y <= top)
                    continue;
                if (b == B_SEA && y <= 19)
                    *col = DIRT;                                    /* the sea bed */
                else if (y == WY - 1 || (y == WY - 2 && (hash3(x, y, z) & 1)))
                    *col = BEDROCK;
                else {
                    *col = STONE;
                    if (y > deep && y < WY - 2 &&
                        (noise3(lat_a, x - x0, y, z - z0, 3) * 3 + noise3(lat_b, x - x0, y, z - z0, 2)) / 4 > 162) {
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
    trees(x0, z0, r0, r1);
}

static int loaded(int x, int z)                 /* is column (x, z) generated? */
{
    int c = SLOT(x >> 3, z >> 3);

    return slot_cx[c] == x >> 3 && slot_cz[c] == z >> 3 && slot_rows[c] == 9;
}

static int block_at(int x, int y, int z)        /* for meshing: a chunk not loaded counts as solid */
{
    if (y < 0)
        return AIR;
    if (y >= WY || !loaded(x, z))
        return BEDROCK;
    return W(x, y, z);
}

static int solid(int x, int y, int z)            /* for walking: a chunk not loaded is a wall */
{
    if (y < 0)
        return 0;
    if (y >= WY || !loaded(x, z))
        return 1;
    return W(x, y, z) != AIR;
}

/* the merged faces of unit u, from its own faces (mesh_unit): per direction and layer, an 8 x 8 mask of
   exposed tiles, covered greedily by rectangles (along a row, then down) */
static void merge_unit(int u)
{
    static unsigned char mask[8][8][8];             /* layer, v, u: tile + 1 */
    static unsigned char used[8];
    int y0 = (u & 3) * 8, d, l, i, j, k, w, h, t, x, y, z, n = 0;
    u32 f;
    unsigned short *list = uface[u];

    for (d = 0; d < 6; d++) {
        gstart[u][d] = n;
        for (i = 0; i < 128; i++)
            ((u32 *)mask)[i] = 0;
        for (l = 0; l < 8; l++)
            used[l] = 0;
        for (k = ustart[u][d]; k < ustart[u][d + 1]; k++) {
            f = list[k];
            x = f & 7; z = f >> 3 & 7; y = (f >> 6 & 31) - y0;
            if (d < 2) { l = x; i = z; j = y; }
            else if (d < 4) { l = y; i = x; j = z; }
            else { l = z; i = x; j = y; }
            mask[l][j][i] = 1 + (f >> 11 & 15);
            used[l] = 1;
        }
        for (l = 0; l < 8; l++) {
            if (!used[l])
                continue;
            for (j = 0; j < 8; j++)
                for (i = 0; i < 8; i++) {
                    t = mask[l][j][i];
                    if (!t)
                        continue;
                    for (w = 1; i + w < 8 && w < MERGE && mask[l][j][i + w] == t; w++)
                        ;
                    for (h = 1; j + h < 8 && h < MERGE; h++) {
                        for (k = 0; k < w && mask[l][j + h][i + k] == t; k++)
                            ;
                        if (k < w)
                            break;
                    }
                    for (y = 0; y < h; y++)
                        for (x = 0; x < w; x++)
                            mask[l][j + y][i + x] = 0;
                    if (n >= GCAP) {
                        gstart[u][6] = 0xFFFF;
                        return;
                    }
                    if (d < 2) { x = l; z = i; y = j; }
                    else if (d < 4) { y = l; x = i; z = j; }
                    else { z = l; x = i; y = j; }
                    gface[u][n++] = x | z << 3 | (y0 + y) << 6 | (u32)(t - 1) << 11 | (u32)(w - 1) << 15 |
                                    (u32)(h - 1) << 17;
                }
        }
    }
    gstart[u][6] = n;
}

static void mesh_unit(int u)
{
    static unsigned char blk[10 * 10 * 10];         /* the unit and a block round it: [y][z][x], from -1 */
    static int step[6] = { -1, 1, -100, 100, -10, 10 };
    int c = u >> 2, y0 = (u & 3) * 8, x0 = CX0(c), z0 = CZ0(c), d, x, y, z, b, n = 0, i;
    unsigned short *out = uface[u];
    unsigned char *q;

    for (y = -1, q = blk; y < 9; y++)
        for (z = -1; z < 9; z++)
            for (x = -1; x < 9; x++, q++)
                *q = (unsigned)x < 8 && (unsigned)z < 8 && (unsigned)(y0 + y) < WY ?
                     W(x0 + x, y0 + y, z0 + z) : block_at(x0 + x, y0 + y, z0 + z);
    for (d = 0; d < 6; d++) {
        ustart[u][d] = n < UNIT_CAP ? n : UNIT_CAP;
        for (y = 0; y < 8; y++)
            for (z = 0; z < 8; z++) {
                i = (y + 1) * 100 + (z + 1) * 10 + 1;
                for (x = 0; x < 8; x++, i++) {
                    b = blk[i];
                    if (b == AIR || blk[i + step[d]] != AIR)
                        continue;
                    if (n < UNIT_CAP)
                        out[n] = x | z << 3 | (y0 + y) << 6 | block_tile[b][d == 2 ? 0 : d == 3 ? 2 : 1] << 11;
                    n++;
                }
            }
    }
    ustart[u][6] = n < UNIT_CAP ? n : UNIT_CAP;
    if (n > max_faces)
        max_faces = n;
    merge_unit(u);
}

static void column(int x, int z)
{
    int y;

    for (y = 0; y < WY && W(x, y, z) == AIR; y++)
        ;
    col_h[z & 63][x & 63] = y;
}

static void chunk_depth(int c)
{
    int x0 = CX0(c), z0 = CZ0(c), x, z, d = 0;

    for (z = z0 - 1; z <= z0 + CHK; z++)
        for (x = x0 - 1; x <= x0 + CHK; x++)
            if (loaded(x, z) && col_h[z & 63][x & 63] > d)
                d = col_h[z & 63][x & 63];
    chunk_deep[c] = d;
}

static int pick(int u);
static int want_lod(int u);

static void remesh(int x, int y, int z)
{
    int c, u;

    if (y < 0 || y >= WY || !loaded(x, z))
        return;
    c = SLOT(x >> 3, z >> 3);
    u = c * 4 + (y >> 3);
    if (slot_mesh[c] <= (y >> 3))
        return;                                     /* not meshed yet: its job will */
    mesh_unit(u);
    pick(u);
}

static void set_block(int x, int y, int z, int b)
{
    int cx, cz, c;

    W(x, y, z) = b;
    column(x, z);
    for (cz = (z - 1) >> 3; cz <= (z + 1) >> 3; cz++)
        for (cx = (x - 1) >> 3; cx <= (x + 1) >> 3; cx++) {
            c = SLOT(cx, cz);
            if (slot_cx[c] == cx && slot_cz[c] == cz && slot_rows[c] == 9)
                chunk_depth(c);
        }
    remesh(x, y, z);
    if ((x & 7) == 0) remesh(x - 1, y, z);
    if ((x & 7) == 7) remesh(x + 1, y, z);
    if ((z & 7) == 0) remesh(x, y, z - 1);
    if ((z & 7) == 7) remesh(x, y, z + 1);
    if ((y & 7) == 0) remesh(x, y - 1, z);
    if ((y & 7) == 7) remesh(x, y + 1, z);
}

/* ------------------------------------------------------------------------------- the ring of chunks */

static void apply_edits(int c)
{
    int i;

    for (i = 0; i < n_edits; i++)
        if (ed_x[i] >> 3 == slot_cx[c] && ed_z[i] >> 3 == slot_cz[c])
            W(ed_x[i], ed_y[i], ed_z[i]) = ed_b[i];
}

static int in_window(int cx, int cz)            /* does the ring hold chunk (cx, cz)? */
{
    int c = SLOT(cx, cz);

    return slot_cx[c] == cx && slot_cz[c] == cz;
}

/* a generation job: a row of columns, or (the ninth) the chunk's edits and columns; then the
   neighbours meshed without it get re-meshed */
static void gen_step(int c)
{
    static int nx[4] = { -1, 1, 0, 0 }, nz[4] = { 0, 0, -1, 1 };
    int x, z, k, n, cx, cz;

    if (slot_rows[c] < 8) {
        gen_rows(c, slot_rows[c], slot_rows[c] + 1);
        slot_rows[c]++;
        return;
    }
    apply_edits(c);
    for (z = CZ0(c); z < CZ0(c) + CHK; z++)
        for (x = CX0(c); x < CX0(c) + CHK; x++)
            column(x, z);
    slot_rows[c] = 9;
    chunk_depth(c);
    for (k = 0; k < 4; k++) {
        cx = slot_cx[c] + nx[k];
        cz = slot_cz[c] + nz[k];
        n = SLOT(cx, cz);
        if (!in_window(cx, cz) || slot_rows[n] != 9)
            continue;
        chunk_depth(n);
        slot_dirty[n] |= (1 << slot_mesh[n]) - 1;
    }
}

static int neighbours_loaded(int c)             /* those in the window, that is */
{
    return (!in_window(slot_cx[c] - 1, slot_cz[c]) || loaded(CX0(c) - 1, CZ0(c))) &&
           (!in_window(slot_cx[c] + 1, slot_cz[c]) || loaded(CX0(c) + CHK, CZ0(c))) &&
           (!in_window(slot_cx[c], slot_cz[c] - 1) || loaded(CX0(c), CZ0(c) - 1)) &&
           (!in_window(slot_cx[c], slot_cz[c] + 1) || loaded(CX0(c), CZ0(c) + CHK));
}

static int chunk_dist(int c)                    /* blocks, eye to the chunk's centre; behind counts more */
{
    int dx = (camx >> SH) - CX0(c) - 4, dz = (camz >> SH) - CZ0(c) - 4, d;

    d = (dx < 0 ? -dx : dx) > (dz < 0 ? -dz : dz) ? (dx < 0 ? -dx : dx) : (dz < 0 ? -dz : dz);
    if (-dx * view_fx - dz * view_fz < 0)
        d += 16;
    return d;
}

/* The world's background work, nearest first, for up to `budget` scanlines (< 0: all of it): generate
   chunks, mesh them once their neighbours are loaded, re-mesh units a neighbour arrived after. A job
   starts only if it should fit (by the most it took lately), so a frame is not overrun; but one runs at
   least every sixth frame, so a busy view still gets its world. */
static void world_jobs(int budget)
{
    static int idle;
    int c, best, bd, d, k, kind, dt;
    u32 t0 = HBLANKS(), t;

    for (;;) {
        best = -1;
        bd = 0x7FFFFFFF;
        jobs_left = 0;
        for (c = 0; c < NCHUNK; c++) {
            if (slot_rows[c] == 9 && slot_mesh[c] == 4 && !slot_dirty[c])
                continue;
            jobs_left++;
            if (slot_rows[c] == 9 && slot_mesh[c] < 4 && !neighbours_loaded(c))
                continue;                           /* its neighbours first */
            d = chunk_dist(c) + (slot_rows[c] == 9 && slot_mesh[c] == 4 ? 64 : 0);     /* re-meshing: last */
            if (d < bd) {
                bd = d;
                best = c;
            }
        }
        if (best < 0)
            return;
        kind = slot_rows[best] < 9 ? 0 : slot_mesh[best] < 4 ? 1 : 2;
        if (budget >= 0 && ((HBLANKS() - t0) & 0xFFFF) + job_est[kind] > (u32)budget && ++idle < 6)
            return;
        idle = 0;
        t = HBLANKS();
        if (kind == 0)
            gen_step(best);
        else if (kind == 1) {
            k = best * 4 + slot_mesh[best]++;
            mesh_unit(k);
            uhas[k] = 0;
        } else {
            for (k = 0; !(slot_dirty[best] >> k & 1); k++)
                ;
            slot_dirty[best] &= ~(1 << k);
            mesh_unit(best * 4 + k);
            ukey[best * 4 + k][0] = -32768;         /* re-pick it; draw the old pick meanwhile */
        }
        dt = (HBLANKS() - t) & 0xFFFF;
        job_est[kind] = dt > job_est[kind] ? dt : job_est[kind] - (job_est[kind] >> 6);   /* slow to trust */
        job_max[kind] = dt > job_max[kind] ? dt : job_max[kind];
        job_count[kind]++;
        job_lines += dt;
    }
}

/* Keep the window round the eye: it moves once the eye comes within R - 2 blocks of an edge (so walking
   to and fro over a chunk's edge does not regenerate a row each time), to leave at least R on each side.
   Slots whose chunk left get the one arriving; cached corners shift with the origin. */
static void follow(void)
{
    int bx = camx >> SH, bz = camz >> SH, nx = wcx0, nz = wcz0, c, cx, cz, dx, dz, i, u;
    u32 v;

    if (!have_window || bx - (R - 2) < wcx0 * CHK || bx + (R - 2) > wcx0 * CHK + 63)
        nx = (bx - R) >> 3;
    if (!have_window || bz - (R - 2) < wcz0 * CHK || bz + (R - 2) > wcz0 * CHK + 63)
        nz = (bz - R) >> 3;
    if (have_window && nx == wcx0 && nz == wcz0)
        return;
    if (have_window) {
        dx = (nx - wcx0) * CHK * BS;
        dz = (nz - wcz0) * CHK * BS;
        for (i = 0; i < ctail; i++) {
            v = cverts[i * 2];
            cverts[i * 2] = VXY(SX(v) - dx, SY(v));
            cverts[i * 2 + 1] -= dz;
        }
    }
    wcx0 = nx;
    wcz0 = nz;
    have_window = 1;
    for (c = 0; c < NCHUNK; c++) {
        cx = wcx0 + (((c & 7) - wcx0) & 7);
        cz = wcz0 + (((c >> 3) - wcz0) & 7);
        if (slot_cx[c] == cx && slot_cz[c] == cz)
            continue;
        slot_cx[c] = cx;
        slot_cz[c] = cz;
        slot_rows[c] = slot_mesh[c] = slot_dirty[c] = 0;
        chunk_deep[c] = 0;
        for (u = c * 4; u < c * 4 + 4; u++) {
            uhas[u] = 0;
            for (i = 0; i < 7; i++)
                ustart[u][i] = gstart[u][i] = 0;
        }
    }
}

static int box_hits(int x, int y, int z);

static void spawn(void)                         /* on the ground near (px, pz): not in a tree, nor on one */
{
    int y, k, b;

    px = (px & ~(BS - 1)) + BS / 2;
    pz = (pz & ~(BS - 1)) + BS / 2;
    for (k = 0; k < 8; k++, px += BS) {
        for (y = 0; y < WY; y++) {
            b = loaded(px >> SH, pz >> SH) ? W(px >> SH, y, pz >> SH) : BEDROCK;
            if (b != AIR && b != NEEDLES && b != LOG)
                break;
        }
        py = y * BS;
        if (!box_hits(px, py, pz))
            break;
    }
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
        if (by >= 0 && by < WY && loaded(bx, bz) && solid(bx, by, bz)) {
            *hx = bx; *hy = by; *hz = bz;
            return 1;
        }
        *ex = bx; *ey = by; *ez = bz;
    }
    return 0;
}

/* ----------------------------------------------------------------------------------------- drawing */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int chunk_in_range(int c)                /* any column of it within R blocks of the camera */
{
    int x0 = CX0(c), z0 = CZ0(c), bx = camx >> SH, bz = camz >> SH, dx, dz;

    dx = bx < x0 ? x0 - bx : bx > x0 + CHK - 1 ? bx - (x0 + CHK - 1) : 0;
    dz = bz < z0 ? z0 - bz : bz > z0 + CHK - 1 ? bz - (z0 + CHK - 1) : 0;
    return dx * dx + dz * dz <= (view_r + 1) * (view_r + 1);
}

static void new_stamp(void)
{
    int i;

    if (++lcur == 0) {
        for (i = 0; i < 9 * 9 * 9; i++)
            lstamp[i] = 0;
        lcur = 1;
    }
}

/* move every cached unit down to the start of the arena, dropping the space of old picks */
static void compact(void)
{
    static short order[NU];
    int n = 0, i, j, u, c = 0, f = 0, k;

    for (u = 0; u < NU; u++)
        if (uhas[u]) {
            for (i = n; i > 0 && ucs[order[i - 1]] > ucs[u]; i--)
                order[i] = order[i - 1];
            order[i] = u;
            n++;
        }
    for (i = 0; i < n; i++) {
        u = order[i];
        for (j = 0; j < ucn[u] * 2; j++)
            cverts[c * 2 + j] = cverts[ucs[u] * 2 + j];
        for (j = 0; j < ufn[u]; j++) {
            for (k = 0; k < 4; k++)
                fslot[f + j][k] = fslot[ufs[u] + j][k];
            ftile[f + j] = ftile[ufs[u] + j];
            fshade[f + j] = fshade[ufs[u] + j];
            fwh[f + j] = fwh[ufs[u] + j];
        }
        ucs[u] = c; ufs[u] = f;
        c += ucn[u]; f += ufn[u];
    }
    ctail = c;
    ftail = f;
}

/* pick a unit's faces that face the camera, with their corners; 0 if the arena had no room */
static int pick(int u)
{
    int c = u >> 2, x0 = CX0(c), z0 = CZ0(c), y0 = (u & 3) * 8;
    int kx = clampi(camx >> SH, x0 - 1, x0 + CHK), ky = clampi(camy >> SH, y0 - 1, y0 + 8);
    int kz = clampi(camz >> SH, z0 - 1, z0 + CHK);
    int d, i, k, x, y, z, li, nf, nc, cs, fs, tries, lod = want_lod(u), w, h, sc[3];
    u32 f;
    unsigned short *start = lod ? gstart[u] : ustart[u];

    ukey[u][0] = kx; ukey[u][1] = ky; ukey[u][2] = kz;
    ulod[u] = lod;
    uhas[u] = 0;                                    /* its old pick is garbage now */
    for (tries = 0; tries < 2; tries++) {
        new_stamp();
        cs = ctail; fs = ftail; nc = nf = 0;
        for (d = 0; d < 6; d++) {
            /* a whole direction facing away: -x faces need the camera left of one of their planes... */
            if ((d == 0 && kx >= x0 + CHK - 1) || (d == 1 && kx <= x0) || (d == 2 && ky >= y0 + 7) ||
                (d == 3 && ky <= y0) || (d == 4 && kz >= z0 + CHK - 1) || (d == 5 && kz <= z0))
                continue;
            for (i = start[d]; i < start[d + 1]; i++) {
                f = lod ? gface[u][i] : uface[u][i];
                x = f & 7; z = (f >> 3) & 7; y = ((f >> 6) & 31) - y0;
                w = lod ? (f >> 15 & 3) + 1 : 1;
                h = lod ? (f >> 17 & 3) + 1 : 1;
                switch (d) {                        /* facing the camera? */
                case 0: if (kx >= x0 + x) continue; break;
                case 1: if (kx <= x0 + x) continue; break;
                case 2: if (ky >= y0 + y) continue; break;
                case 3: if (ky <= y0 + y) continue; break;
                case 4: if (kz >= z0 + z) continue; break;
                default: if (kz <= z0 + z) continue; break;
                }
                if (fs + nf >= MAXF)
                    goto full;
                sc[0] = sc[1] = sc[2] = 1;
                sc[uax[d]] = w;
                sc[vax[d]] = h;
                for (k = 0; k < 4; k++) {
                    int lx = x + corner_off[d][k][0] * sc[0], ly = y + corner_off[d][k][1] * sc[1];
                    int lz = z + corner_off[d][k][2] * sc[2];
                    li = (ly * 9 + lz) * 9 + lx;
                    if (lstamp[li] != lcur) {
                        if (cs + nc >= MAXC - 12)       /* the outline keeps the last 9 */
                            goto full;
                        lstamp[li] = lcur;
                        lslot[li] = nc;
                        cverts[(cs + nc) * 2] = VXY((x0 + lx - OX) * BS, (y0 + ly) * BS);  /* from the */
                        cverts[(cs + nc) * 2 + 1] = (z0 + lz - OZ) * BS;    /* origin: one transform, no cracks */
                        nc++;
                    }
                    fslot[fs + nf][k] = lslot[li];
                }
                ftile[fs + nf] = (f >> 11) & 15;
                fshade[fs + nf] = dir_class[d];
                fwh[fs + nf] = (w - 1) | (h - 1) << 4;
                nf++;
            }
        }
        while (nc % 3) {                            /* RTPT takes three */
            cverts[(cs + nc) * 2] = 0;
            cverts[(cs + nc) * 2 + 1] = 0;
            nc++;
        }
        ucs[u] = cs; ucn[u] = nc; ufs[u] = fs; ufn[u] = nf;
        ctail += nc; ftail += nf;
        uhas[u] = 1;
        n_picked++;
        return 1;
    full:
        compact();
    }
    return 0;                                       /* even a compacted arena has no room: not drawn */
}

/* merged faces for unit u? From LODD blocks (eye to centre, the largest axis); a unit already merged keeps
   them down to LODD - 1, so one at the boundary does not flip back and forth. */
static int want_lod(int u)
{
    int c = u >> 2, dx = (camx >> SH) - CX0(c) - 4, dz = (camz >> SH) - CZ0(c) - 4;
    int dy = (camy >> SH) - (u & 3) * 8 - 4, m;

    if (gstart[u][6] == 0xFFFF)
        return 0;
    dx = dx < 0 ? -dx : dx; dz = dz < 0 ? -dz : dz; dy = dy < 0 ? -dy : dy;
    m = dx > dz ? dx : dz;
    m = m > dy ? m : dy;
    return m >= (uhas[u] && ulod[u] ? LODD - 1 : LODD);
}

static int stale(int u)
{
    int c = u >> 2, x0 = CX0(c), z0 = CZ0(c), y0 = (u & 3) * 8;

    return !uhas[u] || ulod[u] != want_lod(u) || ukey[u][0] != clampi(camx >> SH, x0 - 1, x0 + CHK) ||
           ukey[u][1] != clampi(camy >> SH, y0 - 1, y0 + 8) || ukey[u][2] != clampi(camz >> SH, z0 - 1, z0 + CHK);
}

/* the job queue: re-pick stale units in range, nearest (and in front) first, within a scanline budget;
   a stale unit keeps drawing its old pick meanwhile. budget < 0: all of them. */
static void refresh(int budget)
{
    static short cand[NU];
    static int dist[NU];
    int c, s, u, n = 0, i, best, wx, wz, dd;
    u32 t0 = HBLANKS();

    n_inrange = 0;
    for (c = 0; c < NCHUNK; c++) {
        if (!chunk_in_range(c)) {
            for (s = 0; s < 4; s++)
                uhas[c * 4 + s] = 0;                /* out of range: its space is garbage */
            continue;
        }
        for (s = 0; s < 4; s++) {
            u = c * 4 + s;
            if (ustart[u][6] == 0)
                continue;
            n_inrange++;
            if (!stale(u))
                continue;
            wx = (CX0(c) + 4) * BS - camx;
            wz = (CZ0(c) + 4) * BS - camz;
            dd = (wx < 0 ? -wx : wx) + (wz < 0 ? -wz : wz) + ((s * 8 + 4) * BS - camy < 0 ? camy - (s * 8 + 4) * BS
                                                                                         : (s * 8 + 4) * BS - camy);
            if ((wx * view_fx + wz * view_fz) >> 12 < -URAD)
                dd += 16 * BS;                      /* behind: later */
            if (!uhas[u])
                dd -= 4 * BS;                       /* nothing to show yet: sooner */
            cand[n] = u;
            dist[n] = dd;
            n++;
        }
    }
    n_stale = n;
    while (n > 0 && (budget < 0 || ((HBLANKS() - t0) & 0xFFFF) < (u32)budget)) {
        for (best = 0, i = 1; i < n; i++)
            if (dist[i] < dist[best])
                best = i;
        pick(cand[best]);
        cand[best] = cand[n - 1];
        dist[best] = dist[n - 1];
        n--;
    }
}

static u32 colt[4][512];             /* a face's colour by its shade class and depth >> 3 */
static int class_shade[4] = { 98, 128, 60, 84 };    /* sides x, top, bottom, sides z */

static void make_colours(void)
{
    int k, i, c;

    for (k = 0; k < 4; k++)
        for (i = 0; i < 512; i++) {
            c = class_shade[k] * fog[i] >> 8;
            colt[k][i] = (u32)c << 16 | (u32)c << 8 | (u32)(c - (c >> 3));   /* cold: a little less red */
        }
}

#define shade_rgb(k, z)  (colt[k][(z) < 4096 ? (z) >> 3 : 511])

#define OFF(p)  ((u32)(SX(p) + 1000) > 2000 || (u32)(SY(p) + 1000) > 2000)

/* A face near the camera with a corner behind it (or off the GTE's range): cut it into 4 x 4 and project
   the 25 points, drawing the pieces whose corners are all fine. Most of such a face is usually in view. */
#define SUB     4
#define SPLIT_R (6 * BS)
static u32 sub_xy[25], sub_z[25];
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

/* a world point onto the screen with RTPT's own arithmetic (so edges shared with faces the GTE drew meet
   exactly), but without its divide saturating near the eye; z 0 if too near */
static int screen1(int v, int z, int div, int mid)
{
    if (v > 6 * z || v < -6 * z)
        return v > 0 ? 1023 : -1023;                /* far off the side: OFF */
    return clampi((mid * 65536 + v * div) >> 16, -1023, 1023);
}

static void project(int x, int y, int z, u32 *xy, u32 *sz)
{
    int *m = cam_m, X, Y, Z, div;

    Z = (cam_tr[2] * 4096 + m[6] * x + m[7] * y + m[8] * z) >> 12;
    if (Z < SNEAR) {
        *sz = 0;
        return;
    }
    X = (cam_tr[0] * 4096 + m[0] * x + m[1] * y + m[2] * z) >> 12;
    Y = (cam_tr[1] * 4096 + m[3] * x + m[4] * y + m[5] * z) >> 12;
    div = (170 * 0x20000 / Z + 1) >> 1;             /* RTPT: H * 65536 / SZ, rounded */
    *xy = VXY(screen1(X, Z, div, SCREEN_W / 2), screen1(Y, Z, div, SCREEN_H / 2));
    *sz = Z;
}

/* (tx, ty, tz): the corners' origin relative to the eye */
static void split(u32 *ot, int f, u32 *v, int tx, int ty, int tz)
{
    int s0 = fslot[f][0], s1 = fslot[f][1], s2 = fslot[f][2], i, j, k, n;
    int x0 = SX(v[s0 * 2]), y0 = SY(v[s0 * 2]), z0 = v[s0 * 2 + 1];
    int ux = SX(v[s1 * 2]) - x0, uy = SY(v[s1 * 2]) - y0, uz = (int)v[s1 * 2 + 1] - z0;
    int vx = SX(v[s2 * 2]) - x0, vy = SY(v[s2 * 2]) - y0, vz = (int)v[s2 * 2 + 1] - z0;
    int cx = x0 + (ux + vx) / 2 + tx, cy = y0 + (uy + vy) / 2 + ty, cz = z0 + (uz + vz) / 2 + tz;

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
        for (i = 0; i <= SUB; i++, n++)
            project(rx + ux * i, ry + uy * i, rz + uz * i, &sub_xy[n], &sub_z[n]);
    if (sub_z[12]) {                                /* the rim, a pixel outward: it overlaps the whole faces */
        int cx = SX(sub_xy[12]), cy = SY(sub_xy[12]), px, py;   /* next to it instead of leaving cracks */
        for (n = 0; n < 25; n++)
            if (sub_z[n] && (n < 5 || n >= 20 || n % 5 == 0 || n % 5 == 4)) {
                px = SX(sub_xy[n]); py = SY(sub_xy[n]);
                sub_xy[n] = VXY(px + (px > cx) - (px < cx), py + (py > cy) - (py < cy));
            }
    }
    for (j = 0; j < SUB; j++)
        for (i = 0; i < SUB; i++) {
            k = j * (SUB + 1) + i;
            if (sub_z[k] < SNEAR || sub_z[k + 1] < SNEAR || sub_z[k + SUB + 1] < SNEAR || sub_z[k + SUB + 2] < SNEAR)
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

/* a corner RTPT projected nearer than NEAR, where its divide saturates: again, exactly, in C (the same
   for every face that shares it, so their edges meet); 0 if it is too near even for that */
static int fix(u32 *xy, u32 *z, u32 *v)
{
    if (*z >= NEAR)
        return 1;
    if (*z == 0)
        return 0;
    project(SX(v[0]), SY(v[0]), (int)v[1], xy, z);
    return *z != 0;
}

/* a screen position a pixel further from (cx, cy) on each axis */
static u32 outward(u32 v, int cx, int cy)
{
    int x = SX(v), y = SY(v);

    return VXY(x + (x > cx) - (x < cx), y + (y > cy) - (y < cy));
}

/* draw a unit's picked faces; their corners are projected at psxy[base] on */
static int emit(u32 *ot, int u, int base, int tx, int ty, int tz)
{
    int i, drawn = 0, end = ufs[u] + ufn[u], zi, t;
    u32 a, b, c, d, za, zb, zc, zd, *v = cverts + ucs[u] * 2, *p, *cl;
    u32 *xy = psxy + base, *zz = psz + base;
    unsigned short *sl;

    for (i = ufs[u]; i < end; i++) {
        sl = fslot[i];
        za = zz[sl[0]]; zb = zz[sl[1]]; zc = zz[sl[2]]; zd = zz[sl[3]];
        if (za > FOG1 && zb > FOG1 && zc > FOG1 && zd > FOG1)
            continue;                               /* lost in the fog (and the night) */
        a = xy[sl[0]]; b = xy[sl[1]]; c = xy[sl[2]]; d = xy[sl[3]];
        if (za < NEAR || zb < NEAR || zc < NEAR || zd < NEAR) {
            if (!za && !zb && !zc && !zd)
                continue;                           /* all behind the eye */
            if (!fix(&a, &za, v + sl[0] * 2) || !fix(&b, &zb, v + sl[1] * 2) ||
                !fix(&c, &zc, v + sl[2] * 2) || !fix(&d, &zd, v + sl[3] * 2)) {
                split(ot, i, v, tx, ty, tz);        /* crossing the eye's plane */
                continue;
            }
        }
        {
            /* off the screen? (clamped positions are still on the right side of it) */
            if ((SX(a) < 0 && SX(b) < 0 && SX(c) < 0 && SX(d) < 0) ||
                (SX(a) >= SCREEN_W && SX(b) >= SCREEN_W && SX(c) >= SCREEN_W && SX(d) >= SCREEN_W) ||
                (SY(a) < 0 && SY(b) < 0 && SY(c) < 0 && SY(d) < 0) ||
                (SY(a) >= SCREEN_H && SY(b) >= SCREEN_H && SY(c) >= SCREEN_H && SY(d) >= SCREEN_H))
                continue;
            /* clamped by the GTE (to -1024..1023), or (only near: within 4 blocks) bigger on screen than
               the GPU draws (1023 x 511: it silently drops larger ones)? */
            if (!(OFF(a) || OFF(b) || OFF(c) || OFF(d)) &&
                ((za > 512 && zb > 512 && zc > 512 && zd > 512) || !too_big(a, b, c, d))) {
                zi = (za + zb + zc + zd) >> 4;
                if (zi >= OT_N)
                    zi = OT_N - 1;
                t = ftile[i];
                cl = colt[fshade[i]];
                if (fwh[i]) {                       /* merged: repeat the tile through the texture window */
                    int u1 = (fwh[i] & 15) * 16 + 15, v1 = (fwh[i] >> 4) * 16 + 15;
                    int cx = (SX(a) + SX(b) + SX(c) + SX(d)) >> 2, cy = (SY(a) + SY(b) + SY(c) + SY(d)) >> 2;
                    a = outward(a, cx, cy); b = outward(b, cx, cy);     /* a pixel larger: its long edges */
                    c = outward(c, cx, cy); d = outward(d, cx, cy);     /* cover the cracks (T-junctions) */
                    p = prim_ot(ot, zi, 14);
                    p[0] = 0xE2000000 | 30 | 30 << 5 | (u32)(t * 2) << 10;   /* u, v mod 16, + the tile's */
                    p[1] = 0x3C000000 | cl[za >> 3];
                    p[2] = a;
                    p[3] = (u32)((CLUT_X / 16 + t) | CLUT_Y << 6) << 16;
                    p[4] = cl[zb >> 3];
                    p[5] = b;
                    p[6] = (u32)TPAGE << 16 | u1;
                    p[7] = cl[zc >> 3];
                    p[8] = c;
                    p[9] = v1 << 8;
                    p[10] = cl[zd >> 3];
                    p[11] = d;
                    p[12] = v1 << 8 | u1;
                    p[13] = 0xE2000000;             /* window off again for everything else */
                    drawn++;
                    continue;
                }
                p = prim_ot(ot, zi, 12);
                p[0] = 0x3C000000 | cl[za >> 3];
                p[1] = a;
                p[2] = (u32)((CLUT_X / 16 + t) | CLUT_Y << 6) << 16 | t * 16;
                p[3] = cl[zb >> 3];
                p[4] = b;
                p[5] = (u32)TPAGE << 16 | (t * 16 + 15);
                p[6] = cl[zc >> 3];
                p[7] = c;
                p[8] = 15 << 8 | t * 16;
                p[9] = cl[zd >> 3];
                p[10] = d;
                p[11] = 15 << 8 | (t * 16 + 15);
                drawn++;
                continue;
            }
        }
        if (za || zb || zc || zd)
            split(ot, i, v, tx, ty, tz);            /* near the eye, or crossing its plane */
    }
    return drawn;
}

/* point the GTE at something whose origin is (tx, ty, tz) from the eye */
static void place(int tx, int ty, int tz)
{
    int *m = cam_m;

    cam_tr[0] = (m[0] * tx + m[1] * ty + m[2] * tz) >> 12;
    cam_tr[1] = (m[3] * tx + m[4] * ty + m[5] * tz) >> 12;
    cam_tr[2] = (m[6] * tx + m[7] * ty + m[8] * tz) >> 12;
    gte_matrix(m, cam_tr[0], cam_tr[1], cam_tr[2]);
}

/* cull the units in range against the view, project and draw the rest; returns the faces drawn */
static int draw_world(u32 *ot)
{
    int c, s, u, x0, y0, z0, wx, wy, wz, vx, vy, vz, *m = cam_m, drawn = 0, above, lx, lz;

    n_projected = n_drawn_units = n_buried = 0;
    /* above ground, nothing wholly under the surface of every column around it shows */
    above = loaded(camx >> SH, camz >> SH) && camy >> SH <= col_h[(camz >> SH) & 63][(camx >> SH) & 63];
    lx = camx - OX * BS;                        /* the eye from the origin: the window's 64 blocks fit 16 bits */
    lz = camz - OZ * BS;
    place(-lx, -camy, -lz);
    for (c = 0; c < NCHUNK; c++) {
        x0 = CX0(c);
        z0 = CZ0(c);
        for (s = 0; s < 4; s++) {
            u = c * 4 + s;
            if (!uhas[u] || ufn[u] == 0)
                continue;
            y0 = s * 8;
            if (above && y0 > chunk_deep[c]) {
                n_buried++;
                continue;
            }
            wx = (x0 + 4) * BS - camx; wy = (y0 + 4) * BS - camy; wz = (z0 + 4) * BS - camz;
            vz = (m[6] * wx + m[7] * wy + m[8] * wz) >> 12;
            if (vz < -URAD)
                continue;                           /* behind the eye */
            vx = (m[0] * wx + m[1] * wy + m[2] * wz) >> 12;
            if ((vx < 0 ? -vx : vx) > (vz * 15 >> 4) + URAD * 11 / 8)
                continue;                           /* off to the side (the view is 160 / 170 wide) */
            vy = (m[3] * wx + m[4] * wy + m[5] * wz) >> 12;
            if ((vy < 0 ? -vy : vy) > (vz * 3 >> 2) + URAD * 5 / 4)
                continue;                           /* above or below (120 / 170) */
            if (n_projected + ucn[u] > MAXP)
                continue;
            gte_rtpt(cverts + ucs[u] * 2, psxy + n_projected, psz + n_projected, ucn[u]);
            drawn += emit(ot, u, n_projected, -lx, -camy, -lz);
            n_projected += ucn[u];
            n_drawn_units++;
        }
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
    int ry[9], rx[9];

    view_fx = sy * cp >> 12; view_fy = -sp; view_fz = cy * cp >> 12; view_sy = sy; view_cy = cy;
    ry[0] = cy; ry[1] = 0; ry[2] = -sy; ry[3] = 0; ry[4] = 4096; ry[5] = 0; ry[6] = sy; ry[7] = 0; ry[8] = cy;
    rx[0] = 4096; rx[1] = 0; rx[2] = 0; rx[3] = 0; rx[4] = cp; rx[5] = sp; rx[6] = 0; rx[7] = -sp; rx[8] = cp;
    mat_mul(rx, ry, cam_m);                     /* world -> camera: Rx(-pitch) Ry(-yaw) */
}

/* ------------------------------------------------------------------------------------------- stars */

#define NSTAR   480

static short star_d[NSTAR][3];              /* direction, 4096 long; y < 0 is up */
static unsigned char star_b[NSTAR], star_t[NSTAR], star_tw[NSTAR];  /* brightness, tint, twinkle phase */
static int nstar;

static int isqrt(int v)
{
    int r = 0, b = 1 << 30;

    while (b > v)
        b >>= 2;
    for (; b; b >>= 2) {
        if (v >= r + b) {
            v -= r + b;
            r = (r >> 1) + b;
        } else
            r >>= 1;
    }
    return r;
}

/* Stars over the upper sky, a third of them crowded towards a tilted band (a galaxy edge-on). */
static void make_stars(void)
{
    int x, y, z, l, d, k;

    for (nstar = 0; nstar < NSTAR;) {
        x = (int)(rnd() % 8193) - 4096;
        y = (int)(rnd() % 8193) - 4096;
        z = (int)(rnd() % 8193) - 4096;
        l = (x >> 4) * (x >> 4) + (y >> 4) * (y >> 4) + (z >> 4) * (z >> 4);
        if (l > 65536 || l < 4096)
            continue;                           /* inside the unit sphere, not too near its centre */
        l = isqrt(l) << 4;
        x = x * 4096 / l; y = y * 4096 / l; z = z * 4096 / l;
        if (nstar % 3 == 0) {                   /* squash towards the band's plane, normal (0.42, 0.55, 0.72) */
            d = (x * 1720 + y * 2253 + z * 2949) >> 12;
            k = d * 7 / 8;
            x -= k * 1720 >> 12; y -= k * 2253 >> 12; z -= k * 2949 >> 12;
            l = isqrt((x >> 4) * (x >> 4) + (y >> 4) * (y >> 4) + (z >> 4) * (z >> 4)) << 4;
            if (l == 0)
                continue;
            x = x * 4096 / l; y = y * 4096 / l; z = z * 4096 / l;
        }
        if (y > -40)
            continue;                           /* below the horizon: the snow hides those */
        star_d[nstar][0] = x; star_d[nstar][1] = y; star_d[nstar][2] = z;
        k = rnd() % 100;
        star_b[nstar] = k < 4 ? 255 : k < 16 ? 170 + rnd() % 60 : 50 + rnd() % 100;
        star_t[nstar] = rnd() % 8;              /* 0-3 white, 4-6 blue, 7 warm */
        star_tw[nstar] = rnd() % 3 ? 0 : 1 + rnd() % 255;
        nstar++;
    }
}

static void dot(u32 *ot, int x, int y, u32 c)
{
    u32 *p = prim_ot(ot, OT_N - 1, 2);              /* the farthest bucket: drawn first, under the world */

    p[0] = 0x68000000 | c;
    p[1] = (u32)y << 16 | x;
}

static void draw_stars(u32 *ot)
{
    int *m = cam_m, i, X, Y, Z, x, y, b;
    u32 c;

    for (i = 0; i < nstar; i++) {
        Z = (m[6] * star_d[i][0] + m[7] * star_d[i][1] + m[8] * star_d[i][2]) >> 12;
        if (Z < 600)
            continue;                           /* behind, or too far off the side to be on screen */
        X = (m[0] * star_d[i][0] + m[1] * star_d[i][1] + m[2] * star_d[i][2]) >> 12;
        Y = (m[3] * star_d[i][0] + m[4] * star_d[i][1] + m[5] * star_d[i][2]) >> 12;
        x = SCREEN_W / 2 + X * 170 / Z;
        y = SCREEN_H / 2 + Y * 170 / Z;
        if (x < 1 || y < 1 || x >= SCREEN_W - 1 || y >= SCREEN_H - 1)
            continue;
        b = star_b[i];
        if (star_tw[i])                         /* twinkle: down to half and back, at its own pace */
            b = b * (3072 + isin1k((frame_count * (8 + (star_tw[i] & 15)) + star_tw[i] * 4) & 1023)) >> 12;
        c = star_t[i] < 4 ? RGB(b, b, b) : star_t[i] < 7 ? RGB(b * 3 >> 2, b * 7 >> 3, b) :
            RGB(b, b * 13 >> 4, b * 9 >> 4);
        dot(ot, x, y, c);
        if (star_b[i] == 255) {                 /* the brightest get a small cross */
            c = c >> 2 & 0x3F3F3F;
            dot(ot, x - 1, y, c); dot(ot, x + 1, y, c);
            dot(ot, x, y - 1, c); dot(ot, x, y + 1, c);
        }
    }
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

/* --------------------------------------------------------------------------- kept on the host */

static int edit_fd = -1;                    /* world-SEED.blocks, open to append while a host serves */
static u32 ebuf[256];
static int saved_pos[5];

static char *save_name(char *d, char *ext)
{
    return cat(cat(num(cat(d, "world-"), (int)seed), "."), ext);
}

static void remember(int x, int y, int z, int b)    /* the edit in memory: one per block, the latest */
{
    int i;

    for (i = 0; i < n_edits; i++)
        if (ed_x[i] == x && ed_z[i] == z && ed_y[i] == y) {
            ed_b[i] = b;
            return;
        }
    if (n_edits < MAXEDIT && x == (short)x && z == (short)z) {
        ed_x[n_edits] = x; ed_y[n_edits] = y; ed_z[n_edits] = z; ed_b[n_edits] = b;
        n_edits++;
    }
}

/* An edit, 8 bytes: (x & 0x3FFFFF) | y << 22 | block << 27, then z. */
static void record_edit(int x, int y, int z, int b)
{
    u32 e[2];

    remember(x, y, z, b);
    e[0] = (x & 0x3FFFFF) | (u32)y << 22 | (u32)b << 27;
    e[1] = z;
    if (edit_fd >= 0 && host_write(edit_fd, e, 8) != 8) {
        host_close(edit_fd);
        edit_fd = -1;                           /* the host went away: carry on unsaved */
    }
}

static int sext22(u32 v) { return (int)(v << 10) >> 10; }

/* the edits into memory, before the world is generated; the 64 x 64 world's .edits log (4 bytes each:
   x | z << 6 | y << 12 | block << 17) is converted, once */
static int load_edits(void)
{
    char name[32];
    int fd, n, i, old = 0;

    n_edits = 0;
    save_name(name, "blocks");
    fd = host_open(name, HOST_READ);
    if (fd < 0) {
        save_name(name, "edits");
        fd = host_open(name, HOST_READ);
        old = 1;
    }
    if (fd < 0)
        return 0;
    while ((n = host_read(fd, ebuf, sizeof ebuf)) > 0)
        for (i = 0; old ? i < n / 4 : i + 1 < n / 4; i += old ? 1 : 2)
            if (old && (ebuf[i] >> 17) < NBLOCK)
                remember(ebuf[i] & 63, ebuf[i] >> 12 & 31, ebuf[i] >> 6 & 63, ebuf[i] >> 17);
            else if (!old && (ebuf[i] >> 27) < NBLOCK)
                remember(sext22(ebuf[i]), ebuf[i] >> 22 & 31, (int)ebuf[i + 1], ebuf[i] >> 27);
    host_close(fd);
    if (old) {                                  /* write them out in the new form */
        save_name(name, "blocks");
        fd = host_open(name, HOST_WRITE);
        for (i = 0; fd >= 0 && i < n_edits; i++) {
            ebuf[0] = (ed_x[i] & 0x3FFFFF) | (u32)ed_y[i] << 22 | (u32)ed_b[i] << 27;
            ebuf[1] = ed_z[i];
            host_write(fd, ebuf, 8);
        }
        if (fd >= 0)
            host_close(fd);
    }
    return n_edits;
}

static void save_player(void)               /* every few seconds, if moved */
{
    char name[32];
    int pos[5];

    pos[0] = px; pos[1] = py; pos[2] = pz; pos[3] = yaw; pos[4] = pitch;
    if (edit_fd < 0 || (pos[0] == saved_pos[0] && pos[1] == saved_pos[1] && pos[2] == saved_pos[2] &&
                        pos[3] == saved_pos[3] && pos[4] == saved_pos[4]))
        return;
    save_name(name, "player");
    if (host_save(name, pos, sizeof pos) != sizeof pos)
        return;
    saved_pos[0] = pos[0]; saved_pos[1] = pos[1]; saved_pos[2] = pos[2]; saved_pos[3] = pos[3];
    saved_pos[4] = pos[4];
}

static void load_player(void)
{
    char name[32];
    int pos[5];

    save_name(name, "player");
    if (host_load(name, pos, sizeof pos) != sizeof pos)
        return;
    if (pos[0] >> SH != (short)(pos[0] >> SH) || pos[2] >> SH != (short)(pos[2] >> SH) || pos[1] < 0 ||
        pos[1] >= WY * BS)
        return;                                 /* nonsense: the spawn point */
    px = pos[0]; py = pos[1]; pz = pos[2]; yaw = pos[3] & 1023; pitch = pos[4];
}

static void set_fog(void)                       /* the fog: clear to FOG0, gone by the view radius */
{
    int i;

    for (i = 0; i < 512; i++)
        fog[i] = i * 8 < FOG0 ? 256 : i * 8 > FOG1 ? 0 : (FOG1 - i * 8) * 256 / (FOG1 - FOG0);
}

/* The view distance follows the work: past 82% of a frame on average the fog comes in two blocks, under
   64% it goes back out one, a few times a second at most. Fewer blocks in view cost less, quadratically. */
static void adapt_view(int work)
{
    static int avg = 300, wait;

    if (work > 700)
        return;                                 /* not a frame's work: a halt, or a host call, stopped it */
    avg += (work - avg) >> 3;
    if (++wait < 12)
        return;
    if (avg > 430 && view_r > RMIN)
        view_r -= 2;
    else if (avg < 335 && view_r < R)
        view_r++;
    else
        return;
    wait = 0;
    set_fog();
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
    u32 t0;
    char name[32];
    int edits, c;

    if (edit_fd >= 0)
        host_close(edit_fd);
    seed = s;
    max_faces = 0;
    splash("CARVING THE WORLD");
    edits = load_edits();
    for (c = 0; c < NCHUNK; c++)
        slot_cx[c] = slot_cz[c] = 0x7FFF;           /* no chunk */
    have_window = ctail = ftail = 0;
    px = 32 * BS;                                   /* the spawn point: where the 64 x 64 world's centre was */
    pz = 32 * BS;
    py = -1;
    yaw = 128;
    pitch = -40;
    load_player();
    camx = px;
    camz = pz;
    t0 = job_lines;
    follow();
    world_jobs(-1);                                 /* the window round you, all of it */
    if (py < 0 || box_hits(px, py, pz))
        spawn();                                    /* no place kept, or inside a block now */
    saved_pos[0] = px; saved_pos[1] = py; saved_pos[2] = pz; saved_pos[3] = yaw; saved_pos[4] = pitch;
    host_save("last-world", &seed, 4);
    save_name(name, "blocks");
    edit_fd = host_open(name, HOST_APPEND);
    if (edit_fd >= 0)
        printf("Frostdelve: world %d kept on the host: %d edits\n", (int)seed, edits);
    player();
    setup_camera();
    refresh(-1);
    printf("Frostdelve: world %d: 64 chunks generated and meshed in %d ms, %d faces in the fullest unit\n",
           (int)seed, (int)((job_lines - t0) * 1000 / 15734), max_faces);
}

int main(void)
{
    int d, k, i, hud = 1, hit, hx = 0, hy = 0, hz = 0, ex = 0, ey = 0, ez = 0, sel = 0, drawn = 0, hl;
    u32 *ot, t0, t1;
    int work = 0, budget;
    char line[64], *s;

    gpu_init();
    gpu_pipeline(1);
    gpu_frame_interval(2);                      /* a steady 30 fps */
    pad_init();
    gte_on();
    gte_set_screen(SCREEN_W / 2 << 16, SCREEN_H / 2 << 16, 170);
    upload(TEX_X, 0, 64, 16, tile_strip);
    upload(CLUT_X, CLUT_Y, 256, 1, tile_cluts);
    set_fog();
    make_colours();
    make_stars();
    if (host_load("last-world", &seed, 4) != 4)
        seed = 1225;
    new_world(seed);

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
        if (hit && pad_pressed & PAD_CROSS && W(hx, hy, hz) != BEDROCK) {
            set_block(hx, hy, hz, AIR);
            record_edit(hx, hy, hz, AIR);
        }
        if (hit && pad_pressed & PAD_CIRCLE && ey >= 0 && ey < WY && loaded(ex, ez)) {
            W(ex, ey, ez) = placeable[sel];
            if (box_hits(px, py, pz))
                W(ex, ey, ez) = AIR;                /* not inside the player */
            else {
                set_block(ex, ey, ez, placeable[sel]);
                record_edit(ex, ey, ez, placeable[sel]);
            }
            hit = aim(&hx, &hy, &hz, &ex, &ey, &ez);
        }

        t0 = HBLANKS();
        follow();
        setup_camera();
        n_picked = 0;
        budget = FRAME_LINES - work;                /* what the last frame left over, so it never costs one */
        refresh(budget > BUDGET ? BUDGET : budget < 8 ? 8 : budget);
        t1 = HBLANKS();
        budget -= (t1 - t0) & 0xFFFF;               /* then the world's jobs, in what is left */
        world_jobs(budget < 8 ? 8 : budget);
        t1 = HBLANKS();

        ot = ots[frame_count & 1];
        frame_begin(RGB(5, 7, 18));
        ot_clear(ot, OT_N);
        nsplit = 0;
        draw_stars(ot);
        drawn = draw_world(ot);
        hl = -1;
        if (hit) {                                  /* the outline's corners, after the world's */
            hl = n_projected;
            for (k = 0; k < 9; k++) {
                cverts[(MAXC - 9 + k) * 2] = k < 8 ? VXY((hx + (k & 1) - OX) * BS, (hy + (k >> 1 & 1)) * BS) : 0;
                cverts[(MAXC - 9 + k) * 2 + 1] = k < 8 ? (hz + (k >> 2) - OZ) * BS : 0;
            }
            gte_rtpt(cverts + (MAXC - 9) * 2, psxy + hl, psz + hl, 9);
        }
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
            s = num(s, (int)seed);
            s = cat(s, "  ");
            s = cat(s, biome_name[surface(camx >> SH, camz >> SH, &k, &i, &d)]);
            if (edit_fd >= 0)
                cat(s, "  KEPT ON THE HOST");
            text(8, 20, line, 1, RGB(160, 180, 210), RGB(110, 130, 170), BLEND_NONE);
            s = cat(line, "UNITS ");
            s = num(s, n_drawn_units);
            s = cat(s, "/");
            s = num(s, n_inrange);
            s = cat(s, " BUR ");
            s = num(s, n_buried);
            s = cat(s, " STALE ");
            s = num(s, n_stale);
            s = cat(s, " JOBS ");
            s = num(s, jobs_left);
            s = cat(s, " VIEW ");
            num(s, view_r);
            text(8, 32, line, 1, RGB(160, 180, 210), RGB(110, 130, 170), BLEND_NONE);
            s = cat(line, "BLOCK: ");
            cat(s, block_name[placeable[sel]]);
            text(8, SCREEN_H - 32, line, 1, RGB(220, 235, 255), RGB(150, 180, 220), BLEND_NONE);
            s = cat(line, "FACES ");
            s = num(s, drawn);
            s = cat(s, "  CORNERS ");
            s = num(s, n_projected);
            s = cat(s, "  CPU ");
            s = num(s, work * 100 / 263);
            s = cat(s, "%  ");
            s = num(s, frame_flip_lines ? (15734 + frame_flip_lines / 2) / frame_flip_lines : 0);
            cat(s, " FPS");
            text(8, SCREEN_H - 18, line, 1, RGB(150, 170, 200), RGB(100, 120, 160), BLEND_NONE);
        }
        if (frame_count % 150 == 0)
            save_player();
        work = ((HBLANKS() - t0) & 0xFFFF) - (int)((t1 - t0) & 0xFFFF);   /* all but refresh and jobs */
        stat_work = work;
        adapt_view(work);
        frame_end();
    }
    return 0;
}
