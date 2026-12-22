/*
 * QEMU `virt', RV32, started with -bios none: the bed where ../riscv is
 * tested, since no emulator models the ESP32-S31.
 *
 *   0x02000000  CLINT (10 MHz timer)
 *   0x10000000  16550 UART, polled
 *   0x00100000  sifive_test (reset, power off)
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	REG32(a)	(*(volatile ulong*)(a))
#define	REG8(a)		(*(volatile uchar*)(a))

#define	MTIMECMPLO	REG32(0x02004000)
#define	MTIMECMPHI	REG32(0x02004004)
#define	MTIMELO		REG32(0x0200BFF8)
#define	MTIMEHI		REG32(0x0200BFFC)
#define	UART		0x10000000
#define	SIFIVETEST	REG32(0x00100000)

enum {
	TIMERMHZ	= 10,
	TICK		= TIMERMHZ*1000000/HZ,
	Lsr		= 5,
	LsrDR		= 1<<0,
	LsrTHRE		= 1<<5,
	MTI		= 7,		/* machine timer interrupt */
};

char	machname[] = "qemu-rv32";
static uvlong	nexttick;

extern	char	_end[];

/*
 * `virt' has a debug ROM at 0; the ESP32-S31 has nothing there.  Close it
 * (a locked PMP entry also binds machine mode), so that a nil reference
 * faults here as it does on the chip.  With no matching entry machine mode
 * keeps access to the rest.
 */
void
machearly(void)
{
	__asm__ __volatile__(
		"csrw pmpaddr0, %0\n\t"
		"csrw pmpcfg0, %1"
		:: "r"(0x00100000>>2),		/* 0 to the sifive_test device */
		   "r"(0x80 | 0x08));		/* L, TOR, no R/W/X */
}

void
machinit(void)
{
}

void
machmem(Conf *c)
{
	c->base0 = 0;
	c->npage0 = 0;
	c->base1 = PGROUND((ulong)_end);
	c->npage1 = (RAMTOP - c->base1)/BY2PG;
	c->topofmem = RAMTOP;
#ifdef POOLKB
	/* as little memory as the chip has without PSRAM */
	c->npage1 = POOLKB*1024/BY2PG;
	c->topofmem = c->base1 + c->npage1*BY2PG;
#endif
}

void
machputc(int c)
{
	while((REG8(UART+Lsr) & LsrTHRE) == 0)
		;
	REG8(UART) = c;
}

void
machflush(void)
{
}

int
machgetc(void)
{
	if((REG8(UART+Lsr) & LsrDR) == 0)
		return -1;
	return REG8(UART);
}

static uvlong
mtime(void)
{
	ulong hi, lo;

	do{
		hi = MTIMEHI;
		lo = MTIMELO;
	}while(hi != MTIMEHI);
	return (uvlong)hi<<32 | lo;
}

uvlong
machus(void)
{
	return mtime()/TIMERMHZ;
}

static void
settick(void)
{
	/* never a moment with a deadline in the past */
	MTIMECMPHI = ~0UL;
	MTIMECMPLO = (ulong)nexttick;
	MTIMECMPHI = (ulong)(nexttick>>32);
}

void
machtimerinit(void)
{
	nexttick = mtime() + TICK;
	settick();
	__asm__ __volatile__("csrs mie, %0" :: "r"(1<<MTI));
}

int
machintr(ulong cause)
{
	uvlong now;

	if((cause & 0xfff) != MTI)
		return MInone;
	/* the host stopped QEMU for a while: do not replay the ticks */
	now = mtime();
	nexttick += TICK;
	if(nexttick <= now)
		nexttick = now + TICK;
	settick();
	return MIclock;
}

ulong
machrandom(void)
{
	return MTIMELO*2654435761UL;	/* no entropy here: a test bed */
}

void
machreboot(void)
{
	SIFIVETEST = 0x7777;
}

/* the loader leaves RAM zeroed when no image was given */
void*
machrootfs(ulong *len)
{
	if(REG32(ROOTFSADDR) == 0)
		return nil;
	*len = ROOTFSMAXLEN;
	return (void*)ROOTFSADDR;
}
