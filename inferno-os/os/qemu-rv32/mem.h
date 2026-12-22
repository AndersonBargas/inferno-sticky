/*
 * QEMU's `virt' machine, RV32: RAM at 0x80000000, everything in it.
 */
#include "../riscv/mem-common.h"

#define	RAMBASE		0x80000000
#define	RAMTOP		0x82000000	/* the 32 MB the kernel uses */
#define	KTZERO		RAMBASE
#define	ROOTFSADDR	0x88000000	/* -device loader puts rootfs.img here */
#define	ROOTFSMAXLEN	0x01000000

#define	MTVECMODE	0		/* direct: one entry, CLINT/PLIC */
