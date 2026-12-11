/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * bootldr.S - Clean-room 32-bit META 2.1 bootloader at 0x40000000 (0xC0000000).
 *
 * Compatible with BOTH:
 *   1. Mainline Linux drm/imagination Master Boot (reads <reg, val> pairs from
 *      0xC0000200 until reg == 0, loads argv[0] into D1Ar1, and jumps to _start),
 *   2. Direct Slave Boot (when 0xC0000200 starts with <0, 0> because SegMMU was
 *      already configured by the host over the Slave Port).
 */

	.section .bootldr, "ax", @progbits
	.balign 4
	.global _bootldr_entry
_bootldr_entry:
	/* Mask all interrupts during early boot */
	XOR	TXMASKI, D0Re0, D0Re0
	XOR	TXMASK,  D0Re0, D0Re0

	/* Point A0.2 at uncached boot_conf table: 0xC0000200 */
	MOVT	A0.2, #0xC000
	ADD	A0.2, A0.2, #0x0200

.Lconf_loop:
	GETD	D0Ar4, [A0.2++]		/* reg_addr */
	GETD	D1Ar3, [A0.2++]		/* reg_val  */
	CMP	D0Ar4, #0
	BEQ	.Lconf_done
	SETD	[D0Ar4], D1Ar3
	B	.Lconf_loop

.Lconf_done:
	/* First word after <0, 0> terminator is fw_init arg0 -> D1Ar1 */
	GETD	D1Ar1, [A0.2++]

	/* Jump to main firmware _start at 0x40001000 */
	MOVT	D0Re0, #HI(_start)
	ADD	D0Re0, D0Re0, #LO(_start)
	MOV	PC, D0Re0

	/* Reserve space up to offset 0x200 for host-populated boot_conf[] */
	.org 0x200
	.global _bootldr_conf
_bootldr_conf:
	.long 0
	.long 0
	.long 0
	.long 0
