/*
 * Layout of the trap frame (Inferno/riscv/include/ureg.h), for l.S and C.
 * x1..x31 are at 4*(n-1).  Only #defines.
 */
#define	U_RA		0
#define	U_SP		4
#define	U_T6		120
#define	U_PC		124
#define	U_STATUS	128
#define	U_CAUSE		132
#define	U_TVAL		136
#define	U_FRAME		144		/* multiple of 16: the ABI's sp alignment */
