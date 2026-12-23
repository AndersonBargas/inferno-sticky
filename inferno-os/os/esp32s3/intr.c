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
		print("intrsethandler: irq %d outside the table\n", irq);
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
		print("intrenable: irq %d outside the table\n", irq);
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
		splhi();	/* a wakeup in f may have switched, and sched() returns with interrupts on */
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
/*
 * Fault record in RTC FAST memory (0x600FF000, the upper half of the 8 KB
 * at 0x600FE000; IDF keeps its RTC_NOINIT data there too).  Round 5 used
 * RTC slow memory (0x50000000) and the writes did not survive the reset.
 * It survives the software system reset, so a fault that also kills the console (the USB-Serial-
 * JTAG stops sending mid-line) can still be read at the next boot.
 * fatalfault() fills it first, before any output; faultrecprint() prints
 * and clears it at boot.  Every fault resets the chip after printing; the
 * record that any kind of crash leaves, for /dev/crashlog, is in health.c.
 */
enum {
	FRECBASE	= 0x600FF000,
	FRECMAGIC	= 0x46524543,		/* "FREC" */
	NFPROF		= 8,
	NFSPILL		= 8,
};
typedef struct Frec Frec;
struct Frec {
	ulong	magic;
	ulong	code, epc1, vaddr, depc, ps, wb, ws, exccause;
	ulong	intenable, interrupt;
	ulong	epc[6], eps[6];			/* levels 2..7 */
	ulong	ticks, clockirqs, spurious, stuck;
	long	slot;
	ulong	nprof, prof[NFPROF];
	ulong	usbconf;			/* USB-Serial-JTAG EP1_CONF */
	ulong	up;
	ulong	spillp, spilln;			/* current window spill table */
	ulong	spill[NFSPILL][4];		/* top entries: wb, pc, a0, a1 */
	ulong	sum;
};
int	faultrecseen;
int	*faultslot;			/* wifi: last vtable slot */
ulong	*faultprofbuf;			/* wifi: PC profile ring */
int	*faultprofn;
int	faultprofsz;

static ulong
frecsum(Frec *f)
{
	ulong *p, s;

	s = 0;
	for(p = &f->code; p < &f->sum; p++)
		s = (s << 1 | s >> 31) ^ *p;
	return s;
}

static void
frecfill(int code, ulong epc, ulong vaddr, ulong depc, ulong ps, ulong wb, ulong ws)
{
	volatile Frec *f = (Frec*)FRECBASE;
	ulong v;
	int i, n;

	f->magic = 0;
	f->code = code;
	f->epc1 = epc;
	f->vaddr = vaddr;
	f->depc = depc;
	f->ps = ps;
	f->wb = wb;
	f->ws = ws;
	asm volatile("rsr %0, exccause" : "=r"(v)); f->exccause = v;
	f->intenable = intrgetenable();
	f->interrupt = intrgetpending();
	asm volatile("rsr %0, epc2" : "=r"(v)); f->epc[0] = v;
	asm volatile("rsr %0, epc3" : "=r"(v)); f->epc[1] = v;
	asm volatile("rsr %0, epc4" : "=r"(v)); f->epc[2] = v;
	asm volatile("rsr %0, epc5" : "=r"(v)); f->epc[3] = v;
	asm volatile("rsr %0, epc6" : "=r"(v)); f->epc[4] = v;
	asm volatile("rsr %0, epc7" : "=r"(v)); f->epc[5] = v;
	asm volatile("rsr %0, eps2" : "=r"(v)); f->eps[0] = v;
	asm volatile("rsr %0, eps3" : "=r"(v)); f->eps[1] = v;
	asm volatile("rsr %0, eps4" : "=r"(v)); f->eps[2] = v;
	asm volatile("rsr %0, eps5" : "=r"(v)); f->eps[3] = v;
	asm volatile("rsr %0, eps6" : "=r"(v)); f->eps[4] = v;
	asm volatile("rsr %0, eps7" : "=r"(v)); f->eps[5] = v;
	f->ticks = m->ticks;
	f->clockirqs = clockirqs;
	f->spurious = intrspurious;
	f->stuck = intrstuck;
	f->slot = faultslot != nil ? *faultslot : -2;
	n = faultprofn != nil ? *faultprofn : 0;
	f->nprof = n;
	for(i = 0; i < NFPROF; i++)
		f->prof[i] = (faultprofbuf != nil && faultprofsz > 0 && n - NFPROF + i >= 0)
			? faultprofbuf[(n - NFPROF + i) % faultprofsz] : 0;
	f->usbconf = *(volatile ulong*)0x60038004;
	f->up = (ulong)up;
	{
		extern ulong *_winspillp;
		ulong *t = _winspillp, c, *e;

		f->spillp = (ulong)t;
		c = t != nil ? t[0] : 0;
		f->spilln = c;
		for(i = 0; i < NFSPILL; i++){
			if(t == nil || c < (ulong)i + 1 || c > 128){
				f->spill[i][0] = f->spill[i][1] = f->spill[i][2] = f->spill[i][3] = ~0UL;
				continue;
			}
			e = t + 16 + 16*(c - 1 - i);	/* i = 0: top of the table */
			f->spill[i][0] = e[12];		/* WINDOWBASE when spilled */
			f->spill[i][1] = e[13];		/* PC that spilled */
			f->spill[i][2] = e[0];
			f->spill[i][3] = e[1];
		}
	}
	f->sum = frecsum((Frec*)f);
	f->magic = FRECMAGIC;		/* last: a partial record has no magic */
}

/*
 * Register file of a generic exception (trap.c exchandler), kept next to
 * the fault record: magic, pc, ps, a0..a15.
 */
enum { FREGBASE = FRECBASE + 0x300, FREGMAGIC = 0x52454753 };	/* "REGS" */

void
faultregs(ulong pc, ulong ps, ulong *a)
{
	volatile ulong *r = (ulong*)FREGBASE;
	int i;

	r[0] = 0;
	r[1] = pc;
	r[2] = ps;
	for(i = 0; i < 16; i++)
		r[3+i] = a[i];
	r[0] = FREGMAGIC;
}

static void
faultregsprint(void)
{
	volatile ulong *r = (ulong*)FREGBASE;
	int i;

	if(r[0] != FREGMAGIC)
		return;
	print("  exception regs: pc %#.8lux ps %#.8lux\n   ", r[1], r[2]);
	for(i = 0; i < 16; i++)
		print(" a%d=%#.8lux%s", i, r[3+i], i == 7 ? "\n   " : "");
	print("\n");
	r[0] = 0;
}

/* boot: print the record a fault left before the last reset, if any */
int
faultrecprint(void)
{
	Frec *f = (Frec*)FRECBASE;
	volatile ulong *bc = (ulong*)(FRECBASE + 0x400);	/* boot counter */
	volatile ulong *sl = (ulong*)0x50001000;		/* the same in slow mem */
	volatile ulong *st0 = (ulong*)0x60008050;		/* RTC_CNTL_STORE0 */
	int i;

	/* survival test, printed every boot: does what we wrote last boot
	 * in RTC fast/slow memory and in RTC_CNTL_STORE0 come back? */
	print("rtcmem: fast %#.8lux %#.8lux %#.8lux | boot fast %#.8lux %lud slow %#.8lux %lud | store0 %#.8lux\n",
		((ulong*)f)[0], ((ulong*)f)[1], ((ulong*)f)[2],
		bc[0], bc[1], sl[0], sl[1], *st0);
	if(bc[0] != 0x424f4f54){ bc[0] = 0x424f4f54; bc[1] = 0; }
	bc[1]++;
	if(sl[0] != 0x424f4f54){ sl[0] = 0x424f4f54; sl[1] = 0; }
	sl[1]++;
	if((*st0 & 0xFF000000) == 0xFA000000){
		print("rtcmem: STORE0 says the previous boot faulted: code %lud\n",
			*st0 & 0xFF);
		faultrecseen = 1;
		*st0 = 0;
	}

	if(f->magic != FRECMAGIC)
		return 0;
	if(f->sum != frecsum(f)){
		ulong *w = (ulong*)f;

		/* rounds 7 and 9 had the magic but not the sum: print the
		 * raw words anyway, in the field order of Frec */
		print("fault record: checksum %#lux, expected %#lux; raw words:\n", f->sum, frecsum(f));
		for(i = 0; i < (int)(sizeof(Frec)/sizeof(ulong)); i++)
			print("%s%#.8lux", (i % 8) == 0 ? (i ? "\n  " : "  ") : " ", w[i]);
		print("\n");
	}
	faultrecseen = 1;
	print("fault record from the previous boot (RTC memory):\n");
	print("  code %lud epc1 %#lux vaddr %#lux depc %#lux ps %#lux wb %lud ws %#lux exccause %lud\n",
		f->code, f->epc1, f->vaddr, f->depc, f->ps, f->wb, f->ws, f->exccause);
	print("  intenable %#.8lux interrupt %#.8lux\n", f->intenable, f->interrupt);
	for(i = 0; i < 6; i++)
		print("  level %d: epc %#lux eps %#lux\n", i+2, f->epc[i], f->eps[i]);
	print("  ticks %lud clockirqs %lud spurious %lud stuck %lud last slot %ld\n",
		f->ticks, f->clockirqs, f->spurious, f->stuck, f->slot);
	print("  usb ep1_conf %#lux up %#lux\n", f->usbconf, f->up);
	print("  spill table %#lux count %lud, top entries (wb pc a0 a1):\n", f->spillp, f->spilln);
	for(i = 0; i < NFSPILL; i++)
		print("    %d: %lud %#lux %#lux %#lux\n", i, f->spill[i][0], f->spill[i][1], f->spill[i][2], f->spill[i][3]);
	print("  profile (%lud samples), last %d PCs:", f->nprof, NFPROF);
	for(i = 0; i < NFPROF; i++)
		print(" %#lux", f->prof[i]);
	print("\n");
	faultregsprint();
	f->magic = 0;
	return 1;
}

/*
 * An exception enters with PS.EXCM set, and while it is, the hardware
 * loops the compiler uses run once.  Clear it, with every interrupt
 * masked; returns the PS there was.  First thing in a C handler.
 */
ulong
excmoff(void)
{
	ulong ps;

	asm volatile("rsr %0, ps" : "=r"(ps));
	asm volatile("wsr %0, ps; rsync" :: "r"((ps & ~0x1FUL) | 15));
	return ps;
}

void
fatalfault(int code, ulong epc, ulong vaddr, ulong depc)
{
	ulong ps, wb, ws;

	ps = excmoff();
	asm volatile("rsr %0, windowbase" : "=r"(wb));
	asm volatile("rsr %0, windowstart" : "=r"(ws));
	if((code & 0x80) == 0)		/* else exchandler already did it */
		crashrecord(CrashVector, code, code == 0x7f ? depc : epc, vaddr, ps, nil, nil);
	{
		static int infault;

		/* a second fault inside this one must not overwrite the
		 * record of the first */
		if(infault++ == 0){
			*(volatile ulong*)0x60008050 = 0xFA000000 | (code & 0xFF);	/* STORE0 */
			frecfill(code, epc, vaddr, depc, ps, wb, ws);
		}
	}
	{
		extern int consslow;
		consslow = 1;
	}

	intrputs("\n*** fault: ");
	if(code == 0x7f){
		intrputs("double exception depc=");
		intrhexputs(depc);
	}else{
		intrputs("level ");
		intrdecputs(code);
		if(code == 0x40){
			intrputs(" (window spill table: count/base, current base, pc ");
			intrhexputs(depc);
			intrputs(")");
		}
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
	crashreset();
}
