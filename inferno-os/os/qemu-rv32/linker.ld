/* QEMU virt, -bios none: the kernel is loaded at the start of RAM. */
OUTPUT_ARCH(riscv)
ENTRY(_startup)

SECTIONS
{
	. = 0x80000000;
	.text : {
		KEEP(*(.text.start))
		*(.text .text.*)
	}
	.rodata : ALIGN(16) {
		*(.rodata .rodata.* .srodata .srodata.*)
	}
	.data : ALIGN(16) {
		_data_start = .;
		*(.iromdata .iromdata.*)
		*(.data .data.*)
		__global_pointer$ = . + 0x800;
		*(.sdata .sdata.*)
		. = ALIGN(4);
		_data_end = .;
	}
	_data_load = _data_start;	/* nothing to copy: all in RAM */
	.bss (NOLOAD) : ALIGN(16) {
		_bss_start = .;
		*(.sbss .sbss.* .bss .bss.* COMMON)
		. = ALIGN(16);
		_bss_end = .;
	}
	.stack (NOLOAD) : ALIGN(16) {
		. += 16K;
		_stack_top = .;
	}
	_end = .;
	end = .;
	/DISCARD/ : { *(.eh_frame .eh_frame.* .comment .riscv.attributes) }
}
