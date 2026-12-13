/*
 * Minimal ESP32-S3 bare-metal startup (call0 ABI).
 *
 * Entered by the ESP-IDF second stage bootloader with caches/PSRAM already
 * configured and UART0 at 115200 8N1. We only need a stack, a zeroed BSS
 * and a call to main().
 *
 * l32r can only load from an address below the current PC, so the literals
 * live in their own section, placed by the linker right before .text.
 */

	.section .literal.start, "a"
	.align	4
.Lstack_top:	.word	_stack_top
.Lbss_start:	.word	_bss_start
.Lbss_end:	.word	_bss_end

	.section .text.start, "ax"
	.globl	_start
	.type	_start, @function
	.align	4
_start:
	l32r	a1, .Lstack_top	/* stack top */

	/* zero .bss */
	l32r	a2, .Lbss_start
	l32r	a3, .Lbss_end
	movi	a4, 0
1:	bgeu	a2, a3, 2f
	s32i	a4, a2, 0
	addi	a2, a2, 4
	j	1b

2:	call0	main
3:	j	3b

	.size	_start, . - _start
