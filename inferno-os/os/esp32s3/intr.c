/*
 * ESP32-S3 interrupt controller.
 *
 * Xtensa has 32 interrupt lines (INTENABLE/INTERRUPT) and each peripheral
 * reaches one of them through the "interrupt matrix" (INTERRUPT block at
 * 0x600C2000: one _MAP register per source, 5 bits with the CPU line).
 * The level (1..7) is NOT configurable: it is fixed by the core
 * (XCHAL_INTn_LEVEL in core-isa.h).  In this port we only use level 1 --
 * it is the level the WiFi blob uses (MAC on line 0, BB on line 4 in
 * IDF; the blob picks its own in _set_intr) and the only one a C handler
 * can serve without switching stacks.
 *
 * S3 level 1 has no vector of its own: it enters through the exception
 * vector with EXCCAUSE=4 (see the trap.S header).  trap.S saves the
 * context and calls intrdispatch(), which reads
 * INTERRUPT & INTENABLE & level-1 mask and calls each line's handler,
 * from the highest bit to the lowest (on Xtensa a higher number has
 * priority within the level).
 *
 * Nothing here calls print()/lock() that the interrupted code might hold:
 * an ISR that waits for a lock held by the interrupted process hangs the
 * machine (single core).  The dispatcher uses canlock()/nothing; the clock
 * uses canlock() on its own lock.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

#include "trap.h"

enum {
	INTMATRIX	= 0x600C2000,	/* bloco INTERRUPT (core 0) */

	/* sources (soc/interrupts.h) this port knows */
	SrcSystimer0	= 57,		/* ETS_SYSTIMER_TARGET0_INTR_SOURCE */

	/* level-1 mask (XCHAL_INTLEVEL1_MASK) */
	Level1Mask	= 0x000637FF,
};

/* one _MAP register per source, 5 bits with the CPU line */
#define	INTMAP(f)	(INTMATRIX + 4*(f))

typedef struct Sintr Sintr;
struct Sintr {
	void	(*f)(Ureg*, void*);
	void	*arg;
	char	*name;
	int	level;
	ulong	count;
};

static Sintr	intrtab[NINTR];
static Lock	intrlock;		/* only to (re)install a handler */
static ulong	intrpending;		/* last INTERRUPT read (diagnostics) */

ulong	intrspurious;			/* lines without a handler / that did not drain */
ulong	intrstuck;			/* handler called and the bit stayed set */

/* ------------------------------------------------------------------ */
/* access to the core's special registers */

static ulong
getps(void)
{
	ulong v;

	asm volatile("rsr %0, ps" : "=r"(v));
	return v;
}

ulong
intrgetenable(void)
{
	ulong v;

	asm volatile("rsr %0, intenable" : "=r"(v));
	return v;
}

void
intrsetenable(ulong v)
{
	asm volatile("wsr %0, intenable; rsync" :: "r"(v));
}

ulong
intrgetpending(void)
{
	ulong v;

	asm volatile("rsr %0, interrupt" : "=r"(v));
	return v;
}

/* clear the pending of edge/software sources (level sources are drained
 * at the peripheral; writing here for them is harmless) */
void
intrclear(int irq, int type)
{
	USED(type);
	if(irq < 0 || irq >= NINTR)
		return;
	asm volatile("wsr %0, intclear; rsync" :: "r"(1UL<<irq));
}

int
intrlevel(int irq)
{
	if(irq < 0 || irq >= NINTR)
		return 0;
	return intrtab[irq].level;
}

ulong
intrgetps(void)
{
	return getps();
}

/* ------------------------------------------------------------------ */
/* interrupt matrix: peripheral source -> CPU line */

/*
 * Interrupt-path test with no peripheral at all: set a bit in INTSET
 * (software interrupt, level 1 on lines 0..10) and read INTERRUPT back.
 * Separating this from the rest tells whether the problem is in the core
 * (SR/vector) or in the matrix/peripheral.  It runs masked: it only tests
 * the register, not the dispatcher.
 */
ulong
intrswtest(int line)
{
	ulong p, e;

	if(line < 0 || line >= NINTR)
		return 0;
	e = intrgetenable();
	intrsetenable(e | (1UL<<line));
	asm volatile("wsr %0, intset; rsync" :: "r"(1UL<<line));
	p = intrgetpending();
	asm volatile("wsr %0, intclear; rsync" :: "r"(1UL<<line));
	intrsetenable(e);
	return p;
}

int
intrroute(int source, int line)
{
	if(source < 0 || source > 95 || line < 0 || line >= NINTR)
		return -1;
	*(volatile ulong*)INTMAP(source) = line;
	return 0;
}

int
intrgetroute(int source)
{
	if(source < 0 || source > 95)
		return -1;
	return *(volatile ulong*)INTMAP(source) & 0x1f;
}

/* ------------------------------------------------------------------ */

void
intrinit(void)
{
	int i;

	/* level table (core constant) */
	for(i = 0; i < NINTR; i++){
		if(Level1Mask & (1UL<<i))
			intrtab[i].level = 1;
		else if(i == 14)
			intrtab[i].level = 7;	/* NMI */
		else
			intrtab[i].level = 0;	/* level >1: not supported yet */
		intrtab[i].f = nil;
		intrtab[i].arg = nil;
		intrtab[i].name = nil;
		intrtab[i].count = 0;
	}
	/* start with everything masked; each driver enables its line */
	intrsetenable(0);
	intrpending = 0;
	intrspurious = 0;
	intrstuck = 0;
}

/*
 * Install a line's handler WITHOUT touching INTENABLE.  It is IDF's
 * xt_set_interrupt_handler, which the WiFi shim uses in `_set_isr`: in
 * IDF, `_ints_on` enables the line (esp_cpu_intr_enable), and the order
 * matters -- registering the handler must not fire anything.
 */
void
intrsethandler(int irq, void (*f)(Ureg*, void*), void *arg)
{
	if(irq < 0 || irq >= NINTR){
		print("intrsethandler: irq %d fora da tabela\n", irq);
		return;
	}
	lock(&intrlock);
	intrtab[irq].f = f;
	intrtab[irq].arg = arg;
	unlock(&intrlock);
}

/*
 * Install a CPU line's handler and enable the line in INTENABLE.  The
 * `name` argument follows the port signature (vector index/name); today
 * it is only a label.
 */
void
intrenable(int irq, void (*f)(Ureg*, void*), void *arg, int name)
{
	if(irq < 0 || irq >= NINTR){
		print("intrenable: irq %d fora da tabela\n", irq);
		return;
	}
	lock(&intrlock);
	intrtab[irq].f = f;
	intrtab[irq].arg = arg;
	USED(name);
	unlock(&intrlock);
	intrclear(irq, 0);
	intrsetenable(intrgetenable() | (1UL<<irq));
}

void
intrdisable(int irq, void (*f)(Ureg*, void*), void *arg, int name)
{
	USED(f, arg, name);
	if(irq < 0 || irq >= NINTR)
		return;
	intrsetenable(intrgetenable() & ~(1UL<<irq));
	lock(&intrlock);
	intrtab[irq].f = nil;
	intrtab[irq].arg = nil;
	unlock(&intrlock);
}

/* enable/disable a line without touching the handler (equivalent to
 * IDF's xt_ints_on/xt_ints_off, used by the WiFi shim) */
ulong
ints_on(ulong mask)
{
	ulong old;

	old = intrgetenable();
	intrsetenable(old | mask);
	return old;
}

ulong
ints_off(ulong mask)
{
	ulong old;

	old = intrgetenable();
	intrsetenable(old & ~mask);
	return old;
}

ulong
intrcount(int irq)
{
	if(irq < 0 || irq >= NINTR)
		return 0;
	return intrtab[irq].count;
}

/* ------------------------------------------------------------------ */
/*
 * Level-1 dispatcher, called by trap.S with the Ureg of the interrupted
 * context.  It runs with PS.INTLEVEL=1 and EXCM=0 (see trap.S), so level
 * 1 does not nest but a WindowOverflow/Underflow inside the handler
 * works.
 */
void
intrdispatch(Ureg *ur)
{
	ulong pend, en;
	int i, n;
	Sintr *h;
	void (*f)(Ureg*, void*);
	void *arg;

	en = intrgetenable() & Level1Mask;
	n = 0;
	for(;;){
		pend = intrgetpending() & en;
		intrpending = pend;
		if(pend == 0)
			break;
		if(++n > 64){
			/* level source that does not drain: leave instead of hanging
			 * the kernel (the bit stays pending and comes back next
			 * cycle; the counter gives it away). */
			intrstuck++;
			break;
		}
		/* highest bit first = highest priority on Xtensa */
		for(i = NINTR-1; i >= 0; i--)
			if(pend & (1UL<<i))
				break;
		if(i < 0)
			break;
		h = &intrtab[i];
		f = h->f;
		arg = h->arg;
		if(f == nil){
			/* nobody served it: mask the line so the kernel does not
			 * get stuck re-entering it. */
			intrspurious++;
			intrsetenable(intrgetenable() & ~(1UL<<i));
			en &= ~(1UL<<i);
			intrclear(i, 0);
			continue;
		}
		h->count++;
		f(ur, arg);
	}

	/* clock callbacks may have woken processes; preemption (if
	 * enabled) is decided in the clock handler, not here. */
}

/* ------------------------------------------------------------------ */
/* console output without lock/fmt: usable from an ISR (see uart.c) */

void
intrputs(char *s)
{
	while(*s)
		uartputc(*s++);
}

void
intrhexputs(ulong v)
{
	int i, d;

	for(i = 28; i >= 0; i -= 4){
		d = (v >> i) & 0xf;
		uartputc(d < 10 ? '0'+d : 'a'+d-10);
	}
}

void
intrdecputs(ulong v)
{
	char b[12];
	int i;

	i = sizeof(b);
	b[--i] = 0;
	do{
		b[--i] = '0' + v%10;
		v /= 10;
	}while(v != 0 && i > 0);
	intrputs(&b[i]);
}

/*
 * Emergency output for vectors that should not happen (levels 2..7,
 * double exception).  No print(): only raw UART, because the kernel state
 * here is unknown.
 */
void
fatalfault(int code, ulong epc, ulong vaddr, ulong depc)
{
	ulong ps, wb, ws;

	asm volatile("rsr %0, ps" : "=r"(ps));
	asm volatile("rsr %0, windowbase" : "=r"(wb));
	asm volatile("rsr %0, windowstart" : "=r"(ws));

	intrputs("\n*** fault: ");
	if(code == 0x7f){
		intrputs("double exception depc=");
		intrhexputs(depc);
	}else{
		intrputs("nivel ");
		intrdecputs(code);
	}
	intrputs(" epc1=");
	intrhexputs(epc);
	intrputs(" vaddr=");
	intrhexputs(vaddr);
	intrputs("\n     ps=");
	intrhexputs(ps);
	intrputs(" wb=");
	intrdecputs(wb);
	intrputs(" ws=");
	intrhexputs(ws);
	intrputs(" ticks=");
	intrdecputs(m->ticks);
	intrputs(" irqs=");
	intrdecputs(clockirqs);
	intrputs(" spurious=");
	intrdecputs(intrspurious);
	intrputs(" stuck=");
	intrdecputs(intrstuck);
	intrputs("\n");
	for(;;)
		;
}
