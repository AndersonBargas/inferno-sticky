/*
 * RV32 definitions common to every machine (C and assembler).  A
 * machine's mem.h includes this and adds its memory map; its Makefile
 * sets HEAPLO and HEAPHI (include/interp.h) in MACH_CFLAGS, because
 * libinterp does not read mem.h.
 */
#define _K_		1024
#define _M_		1048576
#define BI2BY		8
#define BI2WD		32
#define BY2WD		4
#define BY2V		8
#define BY2PG		4096
#define WD2PG		(BY2PG/BY2WD)
#define PGSHIFT		12
#define ROUND(s, sz)	(((s)+(sz-1))&~(sz-1))
#define PGROUND(s)	ROUND(s, BY2PG)
#define BIT(n)		(1<<n)
#define BITS(a,b)	((1<<(b+1))-(1<<a))

#define MAXMACH		1
#define KSTACK		8192

#define HZ		100
#define MS2HZ		(1000/HZ)
#define TK2SEC(t)	((t)/HZ)
#define MS2TK(t)	((t)/MS2HZ)

/* no MMU: a pointer is a physical address */
#define KZERO		0x00000000
#define	PADDR(p)	((ulong)(p))
#define	KADDR(a)	((void*)(a))
