/*
 * RISC-V (RV32) Ureg: the frame os/riscv/l.S builds on every trap.  The
 * offsets are the U_* of os/riscv/trap.h; trap.c checks at build time that
 * the two agree.
 */
typedef struct Ureg {
	uint	ra;			/* x1 */
	uint	sp;			/* x2, of the interrupted context */
	uint	gp;
	uint	tp;
	uint	t0;
	uint	t1;
	uint	t2;
	uint	s0;
	uint	s1;
	uint	a0;
	uint	a1;
	uint	a2;
	uint	a3;
	uint	a4;
	uint	a5;
	uint	a6;
	uint	a7;
	uint	s2;
	uint	s3;
	uint	s4;
	uint	s5;
	uint	s6;
	uint	s7;
	uint	s8;
	uint	s9;
	uint	s10;
	uint	s11;
	uint	t3;
	uint	t4;
	uint	t5;
	uint	t6;			/* x31 */
	uint	pc;			/* mepc */
	uint	status;			/* mstatus */
	uint	cause;			/* mcause */
	uint	tval;			/* mtval */
	uint	pad;
} Ureg;
