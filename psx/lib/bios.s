/*
 * BIOS calls for programs (A0/B0/C0 dispatchers). Each stub loads the function number into t1 and
 * jumps to the dispatcher vector in RAM; arguments pass through untouched.
 */
#include "regdef.h"
	.set	noreorder
	.text

#define ACALL(name, n)	.globl name; .ent name; name: li t0, 0xA0; j t0; li t1, n; .end name
#define BCALL(name, n)	.globl name; .ent name; name: li t0, 0xB0; j t0; li t1, n; .end name

ACALL(printf, 0x3F)
ACALL(FlushCache, 0x44)
ACALL(_exit, 0x3A)
BCALL(putchar, 0x3D)

/* void asm_break(void): a break instruction the monitor stops at (it resumes after it) */
	.globl	asm_break
	.ent	asm_break
asm_break:
	break	0x100
	j	ra
	nop
	.end	asm_break

/* void cpu_reset(void): interrupts off, then the reset vector: a warm boot through the whole BIOS */
	.globl	cpu_reset
	.ent	cpu_reset
cpu_reset:
	mtc0	zero, $12		/* SR = 0 */
	nop
	nop
	lui	t0, 0xBFC0
	j	t0
	nop
	.end	cpu_reset

/* void irq_on(void): SR IEc and IM2 (the interrupt controller's line) on */
	.globl	irq_on
	.ent	irq_on
irq_on:
	mfc0	t0, $12
	nop
	ori	t0, t0, 0x0401
	mtc0	t0, $12
	nop
	j	ra
	nop
	.end	irq_on

/*
 * void bios_shell(u32 *row): run the BIOS shell (memory cards, CD player) the way the BIOS does at
 * boot, but opening its menu even with a licensed disc in the drive. row is this BIOS's line of
 * psx/menu/shelltab.h (reboot.c has already checked it against the ROM):
 *   [2] shell source in ROM   [3] bytes the boot code copies to 0x80030000
 *   [4] offset of shell_main's first `jal cdp_check_disc_status`   [5] that jal
 *   [6] packed (v4.x) shells: offset of the decompressor's final `j 0x80030000`, else 0
 * The shell is copied over the caller's .bss, so this is assembly and keeps to registers, the stack
 * and words in .text. An unpacked shell is patched at once (the jal becomes `li v0, -1`); a packed
 * one has its decompressor's last jump pointed at shell_hook, which patches the unpacked shell and
 * enters it. Returns when the shell exits (it found a licensed disc): the caller should reboot.
 */
	.globl	bios_shell
	.ent	bios_shell
bios_shell:
	addiu	sp, sp, -24
	sw	ra, 20(sp)
	lw	t0, 8(a0)		/* from */
	lw	t2, 12(a0)		/* bytes */
	lw	t4, 16(a0)		/* disc check offset */
	lw	t5, 20(a0)		/* its jal */
	lw	t6, 24(a0)		/* decompressor jump offset, or 0 */
	lui	t1, 0x8003		/* to 0x80030000 */
	addu	t2, t1, t2		/* until */
1:	lw	t3, 0(t0)
	addiu	t0, t0, 4
	sw	t3, 0(t1)
	addiu	t1, t1, 4
	bne	t1, t2, 1b
	nop
	lui	t0, 0x8003
	bne	t6, zero, 2f
	nop
	addu	t1, t0, t4		/* unpacked: patch the check now */
	lui	t3, 0x2402
	ori	t3, t3, 0xFFFF		/* li v0, -1 */
	b	3f
	sw	t3, 0(t1)
2:	la	t1, hook_off		/* packed: leave the patch to the hook */
	sw	t4, 0(t1)
	sw	t5, 4(t1)
	la	t3, shell_hook
	srl	t3, t3, 2
	lui	t1, 0x03FF
	ori	t1, t1, 0xFFFF
	and	t3, t3, t1
	lui	t1, 0x0800
	or	t3, t3, t1		/* j shell_hook */
	addu	t1, t0, t6
	sw	t3, 0(t1)
3:	jal	FlushCache
	nop
	lui	t0, 0x8003
	jal	t0			/* the shell (or its unpacking stub) */
	move	a0, zero
	lw	ra, 20(sp)
	addiu	sp, sp, 24
	j	ra
	nop
	.end	bios_shell

/* the v4.x decompressor jumps here instead of 0x80030000, with the shell unpacked and ra restored
   (the shell returns through it). Patch the disc check if it is where the table says, then enter. */
	.globl	shell_hook
	.ent	shell_hook
shell_hook:
	la	t0, hook_off
	sw	ra, 8(t0)
	lw	t1, 0(t0)		/* offset */
	lw	t2, 4(t0)		/* expected jal */
	lui	t3, 0x8003
	addu	t3, t3, t1
	lw	t4, 0(t3)
	nop
	bne	t4, t2, 4f		/* not as expected: run the shell unpatched (it boots the disc) */
	lui	t4, 0x2402
	ori	t4, t4, 0xFFFF
	sw	t4, 0(t3)
4:	jal	FlushCache
	nop
	la	t0, hook_off
	lw	ra, 8(t0)
	lui	t0, 0x8003
	j	t0
	nop
	.end	shell_hook

	.align	2
hook_off:
	.word	0			/* disc check offset */
	.word	0			/* expected jal */
	.word	0			/* the shell's return address */
