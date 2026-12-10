/*
 * GTE (COP2) arithmetic for Perfect Math Class. Each routine loads the GTE, runs one command and
 * stores what it produced through a3: out[0] the answer register, out[1] the wide intermediate, out[2]
 * FLAG. The coprocessor instructions are literal words with their mnemonics alongside: the 2.11
 * assembler has no GTE mnemonics and gets shifted .word expressions wrong. MTC2/CTC2 need two
 * instructions before a command may use the register; reading a result waits for the command.
 */
#include "regdef.h"
	.set	noreorder
	.text

/* void gte_on(void): SR.CU2, so COP2 instructions are allowed */
	.globl	gte_on
	.ent	gte_on
gte_on:
	mfc0	t0, $12
	lui	t1, 0x4000
	or	t0, t0, t1
	mtc0	t0, $12
	nop
	j	ra
	nop
	.end	gte_on

/* identity rotation (1.0 = 0x1000), zero translation; uses t0 */
	.ent	identity
identity:
	li	t0, 0x1000
	.word	0x48C80000		/* ctc2	t0, R11R12 */
	.word	0x48C00800		/* ctc2	zero, R13R21 */
	.word	0x48C81000		/* ctc2	t0, R22R23 */
	.word	0x48C01800		/* ctc2	zero, R31R32 */
	.word	0x48C82000		/* ctc2	t0, R33 */
	.word	0x48C02800		/* ctc2	zero, TRX */
	.word	0x48C03000		/* ctc2	zero, TRY */
	j	ra
	.word	0x48C03800		/* ctc2	zero, TRZ */
	.end	identity

/* void gte_mul(int a, int b, int, int *out): GPF, sf=0: MAC1 = IR0 * IR1, IR1 = MAC1 clamped to +-0x7FFF */
	.globl	gte_mul
	.ent	gte_mul
gte_mul:
	.word	0x48844000		/* mtc2	a0, IR0 */
	.word	0x48854800		/* mtc2	a1, IR1 */
	.word	0x48805000		/* mtc2	zero, IR2 */
	.word	0x48805800		/* mtc2	zero, IR3 */
	nop
	nop
	.word	0x4B90003D		/* gpf (sf=0) */
	.word	0x48084800		/* mfc2	t0, IR1 */
	.word	0x4809C800		/* mfc2	t1, MAC1 */
	.word	0x484AF800		/* cfc2	t2, FLAG */
	nop
	sw	t0, 0(a3)
	sw	t1, 4(a3)
	j	ra
	sw	t2, 8(a3)
	.end	gte_mul

/* void gte_sqr(int a, int, int, int *out): SQR, sf=0, lm=1: MAC1 = IR1 * IR1, IR1 = MAC1 clamped to 0..0x7FFF */
	.globl	gte_sqr
	.ent	gte_sqr
gte_sqr:
	.word	0x48844800		/* mtc2	a0, IR1 */
	.word	0x48805000		/* mtc2	zero, IR2 */
	.word	0x48805800		/* mtc2	zero, IR3 */
	nop
	nop
	.word	0x4AA00428		/* sqr (sf=0, lm=1) */
	.word	0x48084800		/* mfc2	t0, IR1 */
	.word	0x4809C800		/* mfc2	t1, MAC1 */
	.word	0x484AF800		/* cfc2	t2, FLAG */
	nop
	sw	t0, 0(a3)
	sw	t1, 4(a3)
	j	ra
	sw	t2, 8(a3)
	.end	gte_sqr

/* void gte_add(int a, int b, int, int *out): MVMVA, sf=1, RT * V0 + TR with RT = identity, TRX = a and
   V0 = (b, 0, 0): MAC1 = a + b, IR1 = MAC1 clamped to +-0x7FFF */
	.globl	gte_add
	.ent	gte_add
gte_add:
	move	t3, ra
	jal	identity
	nop
	move	ra, t3
	.word	0x48C42800		/* ctc2	a0, TRX */
	andi	a1, a1, 0xFFFF
	.word	0x48850000		/* mtc2	a1, VXY0 */
	.word	0x48800800		/* mtc2	zero, VZ0 */
	nop
	nop
	.word	0x4A480012		/* mvmva rt*v0+tr (sf=1) */
	.word	0x48084800		/* mfc2	t0, IR1 */
	.word	0x4809C800		/* mfc2	t1, MAC1 */
	.word	0x484AF800		/* cfc2	t2, FLAG */
	nop
	sw	t0, 0(a3)
	sw	t1, 4(a3)
	j	ra
	sw	t2, 8(a3)
	.end	gte_add

/* void gte_avg3(int a, int b, int c, int *out): AVSZ3 with ZSF3 = 0x555, one third in 4096ths as real
   code sets it: MAC0 = ZSF3 * (SZ1 + SZ2 + SZ3), OTZ = MAC0 >> 12 clamped to 0..0xFFFF */
	.globl	gte_avg3
	.ent	gte_avg3
gte_avg3:
	li	t0, 0x555
	.word	0x48C8E800		/* ctc2	t0, ZSF3 */
	.word	0x48848800		/* mtc2	a0, SZ1 */
	.word	0x48859000		/* mtc2	a1, SZ2 */
	.word	0x48869800		/* mtc2	a2, SZ3 */
	nop
	nop
	.word	0x4B58002D		/* avsz3 */
	.word	0x48083800		/* mfc2	t0, OTZ */
	.word	0x4809C000		/* mfc2	t1, MAC0 */
	.word	0x484AF800		/* cfc2	t2, FLAG */
	nop
	sw	t0, 0(a3)
	sw	t1, 4(a3)
	j	ra
	sw	t2, 8(a3)
	.end	gte_avg3

/* void gte_div(int n, int d, int, int *out): RTPS, sf=1, RT = identity, H = 1, no offset. V0 = (n, 0, d)
   gives IR1 = n and SZ3 = d, and the perspective divide makes SX2 = IR1 * (H / SZ3) >> 16, with the
   GTE's own 17-bit reciprocal estimate (0x1FFFF and FLAG bit 17 when SZ3 is too small) and SX2
   clamped to -0x400..0x3FF. out[0] = SXY2 (SX2 in the low half), out[1] = SZ3 */
	.globl	gte_div
	.ent	gte_div
gte_div:
	move	t3, ra
	jal	identity
	nop
	move	ra, t3
	li	t0, 1
	.word	0x48C0C000		/* ctc2	zero, OFX */
	.word	0x48C0C800		/* ctc2	zero, OFY */
	.word	0x48C8D000		/* ctc2	t0, H */
	andi	a0, a0, 0xFFFF
	.word	0x48840000		/* mtc2	a0, VXY0 */
	.word	0x48850800		/* mtc2	a1, VZ0 */
	nop
	nop
	.word	0x4A180001		/* rtps (sf=1) */
	.word	0x48087000		/* mfc2	t0, SXY2 */
	.word	0x48099800		/* mfc2	t1, SZ3 */
	.word	0x484AF800		/* cfc2	t2, FLAG */
	nop
	sw	t0, 0(a3)
	sw	t1, 4(a3)
	j	ra
	sw	t2, 8(a3)
	.end	gte_div
