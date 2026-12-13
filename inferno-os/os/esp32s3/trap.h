/*
 * Frame layout saved by the level-1 interrupt / exception vector (trap.S).
 *
 * The same layout is the port's Ureg (Inferno/xtensa/include/ureg.h):
 * a0..a15 of the interrupted context, PS, PC, SAR, the registers of the
 * hardware loops and, on the exception path, EXCCAUSE/EXCVADDR.
 *
 * Included by trap.S (preprocessed) and by C; it only has #defines so it
 * can be used by both.
 */
#define	U_A0		0
#define	U_A1		4
#define	U_A2		8
#define	U_A3		12
#define	U_A4		16
#define	U_A5		20
#define	U_A6		24
#define	U_A7		28
#define	U_A8		32
#define	U_A9		36
#define	U_A10		40
#define	U_A11		44
#define	U_A12		48
#define	U_A13		52
#define	U_A14		56
#define	U_A15		60
#define	U_PS		64
#define	U_PC		68
#define	U_SAR		72
#define	U_LCOUNT	76
#define	U_LBEG		80
#define	U_LEND		84
#define	U_CAUSE		88
#define	U_VADDR		92
#define	U_FRAME		96		/* multiple of 16, see trap.S */
