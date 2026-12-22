/*
 * RV32 kernel entry, traps and context switch (GNU assembler, ilp32 ABI).
 *
 * One hart, machine mode, no MMU: KZERO is 0 and every pointer is a
 * physical address.  Traps run on the stack of the interrupted process.
 */
#include "mem.h"
#include "trap.h"

#define	MIE	8		/* mstatus.MIE */

	.section .text.start, "ax"
	.globl	_startup
_startup:
	csrci	mstatus, MIE
	csrw	mie, zero
	csrr	t0, mhartid
	bnez	t0, park
	.option	push
	.option	norelax
	la	gp, __global_pointer$
	.option	pop
	la	sp, _stack_top
	la	t0, _trapvec
	ori	t0, t0, MTVECMODE
	csrw	mtvec, t0

	/* .data from its load address, when the image runs from flash */
	la	t0, _data_load
	la	t1, _data_start
	la	t2, _data_end
	beq	t0, t1, 2f
1:	bgeu	t1, t2, 2f
	lw	t3, 0(t0)
	sw	t3, 0(t1)
	addi	t0, t0, 4
	addi	t1, t1, 4
	j	1b
2:	la	t1, _bss_start
	la	t2, _bss_end
3:	bgeu	t1, t2, 4f
	sw	zero, 0(t1)
	addi	t1, t1, 4
	j	3b
4:	call	main
park:	wfi
	j	park

	.text
/*
 * Every trap: interrupts and exceptions.  MIE is cleared by the hardware;
 * trap() leaves it clear, except across a sched() from the clock tick,
 * which is why mepc, mstatus and mcause live in the frame.
 */
	.globl	_trapvec
	.balign	64
_trapvec:
	addi	sp, sp, -U_FRAME
	sw	x1, 0(sp)
	sw	x3, 8(sp)
	sw	x4, 12(sp)
	sw	x5, 16(sp)
	sw	x6, 20(sp)
	sw	x7, 24(sp)
	sw	x8, 28(sp)
	sw	x9, 32(sp)
	sw	x10, 36(sp)
	sw	x11, 40(sp)
	sw	x12, 44(sp)
	sw	x13, 48(sp)
	sw	x14, 52(sp)
	sw	x15, 56(sp)
	sw	x16, 60(sp)
	sw	x17, 64(sp)
	sw	x18, 68(sp)
	sw	x19, 72(sp)
	sw	x20, 76(sp)
	sw	x21, 80(sp)
	sw	x22, 84(sp)
	sw	x23, 88(sp)
	sw	x24, 92(sp)
	sw	x25, 96(sp)
	sw	x26, 100(sp)
	sw	x27, 104(sp)
	sw	x28, 108(sp)
	sw	x29, 112(sp)
	sw	x30, 116(sp)
	sw	x31, 120(sp)
	addi	t0, sp, U_FRAME
	sw	t0, U_SP(sp)
	csrr	t0, mepc
	csrr	t1, mstatus
	csrr	t2, mcause
	csrr	t3, mtval
	sw	t0, U_PC(sp)
	sw	t1, U_STATUS(sp)
	sw	t2, U_CAUSE(sp)
	sw	t3, U_TVAL(sp)
	mv	a0, sp
	call	trap
	/* a sched() inside trap() returns with interrupts open */
	csrci	mstatus, MIE
	lw	t0, U_PC(sp)
	lw	t1, U_STATUS(sp)
	lw	t2, U_CAUSE(sp)
	csrw	mepc, t0
	csrw	mcause, t2		/* CLIC: MPIL/MPP live here too */
	csrw	mstatus, t1
	lw	x1, 0(sp)
	lw	x3, 8(sp)
	lw	x4, 12(sp)
	lw	x5, 16(sp)
	lw	x6, 20(sp)
	lw	x7, 24(sp)
	lw	x8, 28(sp)
	lw	x9, 32(sp)
	lw	x10, 36(sp)
	lw	x11, 40(sp)
	lw	x12, 44(sp)
	lw	x13, 48(sp)
	lw	x14, 52(sp)
	lw	x15, 56(sp)
	lw	x16, 60(sp)
	lw	x17, 64(sp)
	lw	x18, 68(sp)
	lw	x19, 72(sp)
	lw	x20, 76(sp)
	lw	x21, 80(sp)
	lw	x22, 84(sp)
	lw	x23, 88(sp)
	lw	x24, 92(sp)
	lw	x25, 96(sp)
	lw	x26, 100(sp)
	lw	x27, 104(sp)
	lw	x28, 108(sp)
	lw	x29, 112(sp)
	lw	x30, 116(sp)
	lw	x31, 120(sp)
	addi	sp, sp, U_FRAME
	mret

/*
 * void trapdrop(void) -- leave the interrupt level without leaving trap().
 * A CLIC core holds its current level (mintstatus.MIL) until mret, and
 * takes nothing of the same level meanwhile: a process that sched() ran
 * from the clock interrupt would never see another tick.  So do an mret
 * to the next instruction, to level 0 with interrupts still masked; the
 * frame has the real mepc, mstatus and mcause.  Harmless without a CLIC.
 */
	.globl	trapdrop
trapdrop:
	li	t0, 0xff<<16		/* mcause.MPIL (CLIC) */
	csrc	mcause, t0
	li	t0, 0x80		/* MPIE: MIE after the mret */
	csrc	mstatus, t0
	li	t0, 3<<11		/* MPP: machine */
	csrs	mstatus, t0
	csrw	mepc, ra
	mret

/* int setlabel(Label*) -- 0 the first time, 1 when gotolabel comes back */
	.globl	setlabel
setlabel:
	sw	sp, 0(a0)
	sw	ra, 4(a0)
	sw	s0, 8(a0)
	sw	s1, 12(a0)
	sw	s2, 16(a0)
	sw	s3, 20(a0)
	sw	s4, 24(a0)
	sw	s5, 28(a0)
	sw	s6, 32(a0)
	sw	s7, 36(a0)
	sw	s8, 40(a0)
	sw	s9, 44(a0)
	sw	s10, 48(a0)
	sw	s11, 52(a0)
	li	a0, 0
	ret

	.globl	gotolabel
gotolabel:
	lw	sp, 0(a0)
	lw	ra, 4(a0)
	lw	s0, 8(a0)
	lw	s1, 12(a0)
	lw	s2, 16(a0)
	lw	s3, 20(a0)
	lw	s4, 24(a0)
	lw	s5, 28(a0)
	lw	s6, 32(a0)
	lw	s7, 36(a0)
	lw	s8, 40(a0)
	lw	s9, 44(a0)
	lw	s10, 48(a0)
	lw	s11, 52(a0)
	li	a0, 1
	ret

/* splhi/spllo return the old MIE bit, which splx takes back */
	.globl	splhi
splhi:
	csrrci	a0, mstatus, MIE
	andi	a0, a0, MIE
	ret

	.globl	spllo
spllo:
	csrrsi	a0, mstatus, MIE
	andi	a0, a0, MIE
	ret

	.globl	splx
	.globl	splxpc
splx:
splxpc:
	andi	a0, a0, MIE
	beqz	a0, 1f
	csrsi	mstatus, MIE
	ret
1:	csrci	mstatus, MIE
	ret

/* int islo(void) -- non-zero with interrupts enabled */
	.globl	islo
islo:
	csrr	a0, mstatus
	andi	a0, a0, MIE
	ret

/*
 * ulong _tas(ulong*) -- 0 if it took the lock.  With a single hart,
 * masking interrupts is enough and works on any memory (an AMO may not,
 * in external PSRAM).  MAXMACH > 1 needs amoswap here.
 */
	.globl	_tas
_tas:
	csrrci	t0, mstatus, MIE
	lw	t1, 0(a0)
	li	t2, 1
	sw	t2, 0(a0)
	andi	t0, t0, MIE
	csrs	mstatus, t0
	mv	a0, t1
	ret

	.globl	gotopc
gotopc:
	jr	a0

/* first entry of a kernel process: kprocchild left func, arg on the stack */
	.globl	kproctramp
kproctramp:
	lw	s0, 0(sp)
	lw	a0, 4(sp)
	addi	sp, sp, 16
	csrsi	mstatus, MIE
	jalr	s0
	mv	a0, s0
	call	kprocreturn
1:	j	1b
