/*
 * ESP32-S3 memory layout for a standalone kernel.
 *
 *   DROM  0x3C010020  .rodata: read-only data mapped from flash by the MMU
 *   IROM  0x42000020  .text:   code executed in place from flash
 *   DRAM  0x3FC88000  .data/.bss and the stack (internal SRAM)
 *
 * The ESP-IDF second stage bootloader (SOC_MMU_DI_VADDR_SHARED) expects the
 * image to contain exactly one DROM and one IROM mapped segment, so .rodata
 * and .text must live in two different flash windows.
 */

ENTRY(_start)

MEMORY
{
	drom (r)  : ORIGIN = 0x3C010020, LENGTH = 4M - 0x10020
	irom (rx) : ORIGIN = 0x42000020, LENGTH = 4M - 0x20
	dram (rw) : ORIGIN = 0x3FC88000, LENGTH = 0x78000
}

SECTIONS
{
	.rodata : ALIGN(16)
	{
		/* bootloader requires esp_app_desc_t at offset 0 of segment 0 */
		KEEP(*(.app_desc))
		*(.rodata .rodata.*)
	} > drom

	.text : ALIGN(4)
	{
		/* l32r only looks backwards: literals must precede code */
		*(.literal .literal.*)
		KEEP(*(.text.start))
		*(.text .text.*)
	} > irom

	.data : ALIGN(4)
	{
		*(.data .data.*)
	} > dram

	.bss (NOLOAD) : ALIGN(4)
	{
		_bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		_bss_end = .;
	} > dram

	_stack_top = ORIGIN(dram) + LENGTH(dram) - 16;

	/DISCARD/ : { *(.comment) *(.note*) *(.xtensa.info) }
}
