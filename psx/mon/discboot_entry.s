/*
 * Disc boot loader entry: the first word of the blob the monitor pages in at DISCBOOT_BASE and calls
 * (mon.c cmd_discboot). Linked first, so the base address is the entry whatever the C compiler lays out.
 */
#include "regdef.h"

	.set	noreorder
	.text

	.globl	discboot_entry
	.ent	discboot_entry
discboot_entry:
	j	discboot
	nop
	.end	discboot_entry

/* void SetConf(evcb, tcb, stack): BIOS A(9Ch), boot_system's kernel_setup with SYSTEM.CNF's numbers */
	.globl	SetConf
	.ent	SetConf
SetConf:
	li	t0, 0xA0
	j	t0
	li	t1, 0x9C
	.end	SetConf
