/*
 * GTE (COP2) routines for Ice Knot (psx/fx/main.c): load the matrices, then project and light whole vertex
 * arrays three at a time (RTPT, NCCT). The 2.11 assembler has no GTE mnemonics, so the coprocessor
 * instructions are literal words with the mnemonic alongside. Reading a GTE register (mfc2, swc2) waits for
 * the command in flight; mfc2 has a load delay slot; a command needs a nop after the lwc2 that feeds it.
 */
#include "regdef.h"
	.set	noreorder
	.text

/* void fx_gte_on(void): SR.CU2, so COP2 instructions are allowed */
	.globl	fx_gte_on
	.ent	fx_gte_on
fx_gte_on:
	mfc0	t0, $12
	lui	t1, 0x4000
	or	t0, t0, t1
	mtc0	t0, $12
	nop
	j	ra
	nop
	.end	fx_gte_on

/* void gte_set_rt(u32 m[5], int tx, int ty, int tz): rotation (R11|R12<<16, R13|R21<<16, R22|R23<<16,
   R31|R32<<16, R33; 1.0 = 0x1000) and translation */
	.globl	gte_set_rt
	.ent	gte_set_rt
gte_set_rt:
	lw	t0, 0(a0)
	lw	t1, 4(a0)
	lw	t2, 8(a0)
	lw	t3, 12(a0)
	lw	t4, 16(a0)
	.word	0x48C80000		/* ctc2	t0, $0 */
	.word	0x48C90800		/* ctc2	t1, $1 */
	.word	0x48CA1000		/* ctc2	t2, $2 */
	.word	0x48CB1800		/* ctc2	t3, $3 */
	.word	0x48CC2000		/* ctc2	t4, $4 */
	.word	0x48C52800		/* ctc2	a1, $5 */
	.word	0x48C63000		/* ctc2	a2, $6 */
	j	ra
	.word	0x48C73800		/* ctc2	a3, $7 */
	.end	gte_set_rt

/* void gte_set_light(u32 llm[5], u32 lcm[5]): light direction matrix (rows: the three lights' directions
   in object space) and light colour matrix (columns: their colours), packed as for gte_set_rt */
	.globl	gte_set_light
	.ent	gte_set_light
gte_set_light:
	lw	t0, 0(a0)
	lw	t1, 4(a0)
	lw	t2, 8(a0)
	lw	t3, 12(a0)
	lw	t4, 16(a0)
	.word	0x48C84000		/* ctc2	t0, $8 */
	.word	0x48C94800		/* ctc2	t1, $9 */
	.word	0x48CA5000		/* ctc2	t2, $10 */
	.word	0x48CB5800		/* ctc2	t3, $11 */
	.word	0x48CC6000		/* ctc2	t4, $12 */
	lw	t0, 0(a1)
	lw	t1, 4(a1)
	lw	t2, 8(a1)
	lw	t3, 12(a1)
	lw	t4, 16(a1)
	.word	0x48C88000		/* ctc2	t0, $16 */
	.word	0x48C98800		/* ctc2	t1, $17 */
	.word	0x48CA9000		/* ctc2	t2, $18 */
	.word	0x48CB9800		/* ctc2	t3, $19 */
	j	ra
	.word	0x48CCA000		/* ctc2	t4, $20 */
	.end	gte_set_light

/* void gte_set_bk(int r, int g, int b): the ambient light (0x1000 = full) */
	.globl	gte_set_bk
	.ent	gte_set_bk
gte_set_bk:
	.word	0x48C46800		/* ctc2	a0, $13 */
	.word	0x48C57000		/* ctc2	a1, $14 */
	j	ra
	.word	0x48C67800		/* ctc2	a2, $15 */
	.end	gte_set_bk

/* void gte_set_screen(int ofx, int ofy, int h): screen offset (16.16) and projection distance */
	.globl	gte_set_screen
	.ent	gte_set_screen
gte_set_screen:
	.word	0x48C4C000		/* ctc2	a0, $24 */
	.word	0x48C5C800		/* ctc2	a1, $25 */
	j	ra
	.word	0x48C6D000		/* ctc2	a2, $26 */
	.end	gte_set_screen

/* void gte_rtpt(u32 *v, u32 *sxy, u32 *sz, int n): project n vertices (n a multiple of 3; two words each,
   VXY and VZ) to screen positions (SXY: y << 16 | x) and depths (SZ) */
	.globl	gte_rtpt
	.ent	gte_rtpt
gte_rtpt:
1:
	.word	0xC8800000		/* lwc2	$0, 0(a0) */
	.word	0xC8810004		/* lwc2	$1, 4(a0) */
	.word	0xC8820008		/* lwc2	$2, 8(a0) */
	.word	0xC883000C		/* lwc2	$3, 12(a0) */
	.word	0xC8840010		/* lwc2	$4, 16(a0) */
	.word	0xC8850014		/* lwc2	$5, 20(a0) */
	nop
	.word	0x4A280030		/* RTPT: perspective-transform V0, V1, V2 */
	addiu	a0, a0, 24
	.word	0xE8AC0000		/* swc2	$12, 0(a1) */
	.word	0xE8AD0004		/* swc2	$13, 4(a1) */
	.word	0xE8AE0008		/* swc2	$14, 8(a1) */
	.word	0x48088800		/* mfc2	t0, $17 */
	.word	0x48099000		/* mfc2	t1, $18 */
	.word	0x480A9800		/* mfc2	t2, $19 */
	addiu	a3, a3, -3
	sw	t0, 0(a2)
	sw	t1, 4(a2)
	sw	t2, 8(a2)
	addiu	a1, a1, 12
	bgtz	a3, 1b
	addiu	a2, a2, 12
	j	ra
	nop
	.end	gte_rtpt

/* void gte_ncct(u32 *nrm, u32 *rgb, int n, u32 rgbc): light n normals (a multiple of 3) with the light
   matrices and ambient, times the material colour rgbc; its top byte (CODE) is copied into every result,
   so 0x30 makes each one the first word of a gouraud triangle */
	.globl	gte_ncct
	.ent	gte_ncct
gte_ncct:
	.word	0x48873000		/* mtc2	a3, $6 */
	nop
	nop
1:
	.word	0xC8800000		/* lwc2	$0, 0(a0) */
	.word	0xC8810004		/* lwc2	$1, 4(a0) */
	.word	0xC8820008		/* lwc2	$2, 8(a0) */
	.word	0xC883000C		/* lwc2	$3, 12(a0) */
	.word	0xC8840010		/* lwc2	$4, 16(a0) */
	.word	0xC8850014		/* lwc2	$5, 20(a0) */
	nop
	.word	0x4B18043F		/* NCCT: light normals V0, V1, V2, times RGBC */
	addiu	a0, a0, 24
	.word	0xE8B40000		/* swc2	$20, 0(a1) */
	.word	0xE8B50004		/* swc2	$21, 4(a1) */
	.word	0xE8B60008		/* swc2	$22, 8(a1) */
	addiu	a2, a2, -3
	bgtz	a2, 1b
	addiu	a1, a1, 12
	j	ra
	nop
	.end	gte_ncct
