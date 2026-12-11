/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * start.S - META 2.1 C runtime startup at 0x40001000.
 * Note: META stack (A0StP) is 8-byte aligned and grows UPWARD!
 */

	.section .text.startup, "ax", @progbits
	.balign 4
	.global _start
_start:
	/* Initialize ascending stack pointer A0StP = 0x3888C000 and A1GbP */
	MOVT	A0StP, #0x3888
	ADD	A0StP, A0StP, #0xC000
	MOVT	A1GbP, #0x3888
	ADD	A1GbP, A1GbP, #0x0000

	/* Zero .bss [__bss_start .. __bss_end) */
	MOVT	D0Ar4, #HI(__bss_start)
	ADD	D0Ar4, D0Ar4, #LO(__bss_start)
	MOVT	D0Ar2, #HI(__bss_end)
	ADD	D0Ar2, D0Ar2, #LO(__bss_end)
	MOV	A0.2, D0Ar4
	XOR	D1Ar3, D1Ar3, D1Ar3
.Lbss_loop:
	CMP	D0Ar4, D0Ar2
	BHS	.Lbss_done
	SETD	[A0.2++], D1Ar3
	ADD	D0Ar4, D0Ar4, #4
	B	.Lbss_loop

.Lbss_done:
	/* Call C entry point: void fw_main(fw_u32 boot_arg) (D1Ar1 preserved) */
	CALLR	D1RtP, _fw_main

	/* Clean halt if fw_main returns: clear TXENABLE */
.Lhalt:
	XOR	TXENABLE, D0Re0, D0Re0
	B	.Lhalt
