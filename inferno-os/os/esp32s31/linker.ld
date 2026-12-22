/*
 * An ESP-IDF application image.  The second stage bootloader wants exactly
 * two segments in flash, each at an address equal to its file offset
 * modulo 64 KB, and the first one beginning with esp_app_desc_t; 0x20 is
 * the image and segment headers.  It copies the SRAM segment itself.
 */
OUTPUT_ARCH(riscv)
ENTRY(_startup)

MEMORY
{
	drom (r)   : ORIGIN = 0x40000020, LENGTH = 32M - 0x20
	sram (rwx) : ORIGIN = 0x2F000000, LENGTH = 0x7A000
}

/* the ROM's entries (esp32s31.rom.ld) */
romsoftwarereset = 0x2f800094;
romspiconfig = 0x2f80011c;
romspistart = 0x2f800120;
romspimode = 0x2f800124;
romcachewb = 0x2f8005f0;

SECTIONS
{
	.flash.rodata : {
		KEEP(*(.app_desc))
		*(.iromdata .iromdata.*)	/* console FS: only read */
		*(.rodata .rodata.* .srodata .srodata.*)
		. = ALIGN(16);
	} > drom

	.flash.text ALIGN(0x10000) + 0x20 : {
		KEEP(*(.text.start))
		*(.text .text.*)
		. = ALIGN(16);
	} > drom

	.data : ALIGN(16) {
		_data_start = .;
		*(.data .data.*)
		__global_pointer$ = . + 0x800;
		*(.sdata .sdata.*)
		. = ALIGN(16);
		_data_end = .;
	} > sram
	_data_load = _data_start;	/* the bootloader put it there */
	.bss (NOLOAD) : ALIGN(16) {
		_bss_start = .;
		*(.sbss .sbss.* .bss .bss.* COMMON)
		. = ALIGN(16);
		_bss_end = .;
	} > sram
	.stack (NOLOAD) : ALIGN(16) {
		. += 8K;
		_stack_top = .;
	} > sram
	_end = .;
	end = .;
	/DISCARD/ : { *(.eh_frame .eh_frame.* .comment .riscv.attributes) }
}
