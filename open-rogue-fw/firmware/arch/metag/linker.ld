/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
OUTPUT_ARCH(metag)
ENTRY(_bootldr_entry)

MEMORY
{
	BOOTLDR (rwx) : ORIGIN = 0x40000000, LENGTH = 0x00001000
	CODE    (rx)  : ORIGIN = 0x40001000, LENGTH = 0x0002F000
	DATA    (rw)  : ORIGIN = 0x38880000, LENGTH = 0x0000C000
}

SECTIONS
{
	.bootldr 0x40000000 : {
		KEEP(*(.bootldr))
	} > BOOTLDR

	.text 0x40001000 : ALIGN(4) {
		KEEP(*(.text.startup))
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > CODE

	.data 0x38880000 : ALIGN(8) {
		*(.data .data.*)
		. = ALIGN(8);
	} > DATA

	.bss (NOLOAD) : ALIGN(8) {
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(8);
		__bss_end = .;
	} > DATA

	/DISCARD/ : {
		*(.comment)
		*(.note*)
		*(.eh_frame*)
	}
}
