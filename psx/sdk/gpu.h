/*
 * A tiny GPU runtime for disc programs: 320x240 NTSC, double buffered, primitives in a DMA linked
 * list, our own font as a 4bpp texture. Interrupts are masked (I_MASK = 0) and VSync is polled, so
 * nothing here needs the BIOS once the program is running.
 */
typedef unsigned long u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define SCREEN_W 320
#define SCREEN_H 240

/* colours are 0xBBGGRR, as the GPU takes them; RGB() reads naturally */
#define RGB(r, g, b) ((u32)(b) << 16 | (u32)(g) << 8 | (u32)(r))

/* blend modes (the GPU's ABR): -1 opaque */
#define BLEND_NONE  (-1)
#define BLEND_HALF  0           /* B/2 + F/2 */
#define BLEND_ADD   1           /* B + F */
#define BLEND_SUB   2           /* B - F */
#define BLEND_QUART 3           /* B + F/4 */

/* glyph codes for the font's symbols. newscc has no string-literal concatenation, so inside a
   string write the octal escape itself ("1 + 1 = \200"); these are for whole-string use */
#define CH_NINE     "\200"
#define CH_CROSS    "\201"
#define CH_CIRCLE   "\202"
#define CH_FLAKE    "\203"
#define CH_UPDOWN   "\204"
#define CH_CURSOR   "\205"
#define CH_SQUARE   "\206"
#define CH_TRIANGLE "\207"

void gpu_init(void);
void frame_begin(u32 clear);    /* start a frame in the back buffer, cleared to a colour */
void frame_clear_area(int x, int y, int w, int h);  /* what frame_begin clears; default the whole screen */
void frame_end(void);           /* send it, wait for the GPU and VSync, show it */
extern u32 frame_count;
extern u32 frame_flip_lines;    /* scanlines between the last two frames shown: 263 = 60 fps */
/* Pipelined drawing: frame_end starts this frame's list and returns while the GPU draws it, showing the
   previous frame; the CPU builds the next frame meanwhile. Each frame gets half the packet buffer. Data a
   list points into (an ordering table) must not be reused the next frame: keep two and alternate. */
void gpu_pipeline(int on);
/* Show a new frame every n VSyncs: 2 is a steady 30 fps (time movement per frame accordingly) */
void gpu_frame_interval(int n);
/* the last frame's timing in scanlines (root counter 1 on hblank; 263 lines = one NTSC frame):
   building primitives (frame_begin to frame_end) and the GPU drawing them */
extern u32 frame_cpu_lines, frame_gpu_lines;
extern u32 boot_imask;          /* the interrupt mask the BIOS left us, before gpu_init cleared it */

extern void (*gpu_idle)(void);  /* called while waiting for the GPU or VSync (CD streaming) */
void upload(int x, int y, int w, int h, u32 *data);    /* to VRAM; w in halfwords, w*h/2 words a multiple of 16 */
/* the same at the frame's end (frame_end), when the GPU is idle: no wait on the frame it is drawing.
   data must stay unchanged until then; a later call for the same rectangle replaces an earlier one */
void upload_later(int x, int y, int w, int h, u32 *data);
void upload_flush(void);                /* do the put-off uploads now, before their data is reused */
/* a 4bpp texture as a screen rectangle (w <= 256: one texture page, starting at vram_x, a multiple of 64) */
void sprite4(int x, int y, int w, int h, int vram_x, int vram_y, int clut_x, int clut_y);

int gpu_version(void);          /* 2: 208-pin GPU; 0: the old 160-pin one */

u32 *prim(int words);           /* reserve a primitive in this frame's list */
/* A node of the list should be at most 16 words (with its tag, 17): the DMA does not wait for room
   in the GPU's 16-word FIFO within a node, and on the SCPH-5501 a 64-word node of sprites drew
   nothing and a 252-word one drew garbage, then hung the GPU. Libgpu's largest primitive is 13 words. */

/* For hand-written loops that make many nodes at once: prim_open gives the free space (room for at
   least words), the caller writes nodes into it, each tag its size << 24 | the next node's address,
   then prim_close links them into the list: first and last are the first and last tags, end the word
   after the last node. last 0 means nothing was written. */
u32 *prim_open(int words);
int prim_used(void);                    /* words of this frame's list so far (PK_WORDS: gpu.c) */
void prim_close(u32 *first, u32 *last, u32 *end);
/* Ordering tables: n buckets, drawn from ot[n-1] (far) down to ot[0] (near). ot_clear links the empty
   buckets by DMA channel 6 (OTC); prim_ot reserves a primitive in bucket z; ot_draw splices the table
   into this frame's list at this point, so prim() after it draws over the whole table. */
void ot_clear(u32 *ot, int n);
u32 *prim_ot(u32 *ot, int z, int words);
void ot_draw(u32 *ot, int n);
void blend_mode(int mode);      /* for untextured semi-transparent primitives */

void quad_grad(int x0, int y0, int x1, int y1, u32 c0, u32 c1, u32 c2, u32 c3, int blend);
void rect(int x, int y, int w, int h, u32 c, int blend);
void rect_vgrad(int x, int y, int w, int h, u32 top, u32 bottom, int blend);
void rect_hgrad(int x, int y, int w, int h, u32 left, u32 right, int blend);
void tri(int x0, int y0, int x1, int y1, int x2, int y2, u32 c, int blend);
void tri_grad(int x0, int y0, int x1, int y1, int x2, int y2, u32 c0, u32 c1, u32 c2, int blend);
void ellipse(int cx, int cy, int rx, int ry, u32 c, u32 edge, int blend);     /* filled, gouraud to the edge */

/* text: returns the width in pixels. scale >= 1; colours: top and bottom of the glyphs (a gradient,
   0x80 per channel = the texture's own white... 0xFF brightens); wave: pixels of sine bob per glyph */
int text(int x, int y, char *s, int scale, u32 top, u32 bottom, int blend);
int text_wave(int x, int y, char *s, int scale, u32 top, u32 bottom, int blend, int amp, int phase);
int text_width(char *s, int scale);
int char_width(int c, int scale);       /* advance of one glyph, spacing included */
void clip_rect(int x, int y, int w, int h);
void clip_reset(void);
void text_outline(int x, int y, char *s, int scale, u32 top, u32 bottom, u32 edge, int amp, int phase);
/* one glyph as an arbitrary quad (rotation, squash): corners top-left, top-right, bottom-left, bottom-right */
void glyph_quad(int ch, int *xy, u32 c, int blend);

int isin(int a);                /* a in 256ths of a turn, result scaled by 4096 */
int icos(int a);
u32 rnd(void);
u32 lerp_rgb(u32 a, u32 b, int t);     /* t: 0..256 */
