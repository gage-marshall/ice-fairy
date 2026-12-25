/*
 * The GTE (COP2): 3D transform and lighting. Call gte_on() once, set the screen, a matrix and lights,
 * then project and light whole vertex arrays (gte.s does three vertices per command).
 *
 * Fixed point: matrices and normals 1.0 = 4096; vertices are plain 16-bit integers. A vertex is two words,
 * VXY(x, y) and its z; RTPT writes screen positions as y << 16 | x, ready for a GPU vertex word.
 */
void gte_on(void);                                  /* allow COP2 instructions (SR.CU2) */
void gte_set_screen(int ofx, int ofy, int h);       /* offset 16.16 (e.g. 160 << 16), projection distance */
void gte_set_rt(u32 *m, int tx, int ty, int tz);    /* packed rotation (see mat_pack) and translation */
void gte_set_light(u32 *llm, u32 *lcm);             /* packed light direction and colour matrices */
void gte_set_bk(int r, int g, int b);               /* ambient light, 4096 = full */
void gte_rtpt(u32 *v, u32 *sxy, u32 *sz, int n);    /* project n vertices (n a multiple of 3) */
void gte_ncct(u32 *nrm, u32 *rgb, int n, u32 rgbc); /* light n normals times rgbc; rgbc's top byte (e.g. 0x30,
                                                       a gouraud triangle) is copied into each result */

#define VXY(x, y)   ((u32)((y) & 0xFFFF) << 16 | ((x) & 0xFFFF))
#define SX(sxy)     ((short)(sxy))                  /* the parts of a screen position */
#define SY(sxy)     ((int)(sxy) >> 16)

/* matrices (mat.c): 3x3 row-major ints, 1.0 = 4096; angles in 1024ths of a turn */
int isin1k(int a);
int icos1k(int a);
void mat_mul(int *a, int *b, int *o);               /* o = a * b */
void mat_rotate(int ax, int ay, int az, int *m);    /* Rz * Ry * Rx */
void mat_pack(int *m, u32 *o);                      /* to the GTE's five-register layout */
void gte_matrix(int *m, int tx, int ty, int tz);    /* pack and load a rotation, with a translation */
/* lights: dir's rows point toward each of three lights, in camera space (x right, y down, z into the
   screen), 4096 long; col's columns are their colours; m is the object's rotation, so the lights stay
   put while it turns */
void gte_lights(int *dir, int *col, int *m);
