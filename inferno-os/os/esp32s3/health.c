/*
 * System health: the watchdog of normal running, the crash record and the
 * safe boot (docs/health.md).
 *
 * Watchdog.  The clock tick feeds the hardware watchdog (TIMG0, clock.c
 * wdtarm) only while the system makes progress:
 *
 *   interrupts	the tick itself: with interrupts off for Hwms nobody
 *		feeds, and the chip resets;
 *   scheduler	the console kproc runs at every tick or so (uart.c), so
 *		healthrun() stops only when some process holds the CPU:
 *		this port does not preempt.  A sector erased (flashwr.c)
 *		and a step of the Dis VM count too: both are work done;
 *   Dis VM	while a Dis process is ready, the VM must finish a step
 *		(dis.c dissteps): it does not when the process that holds
 *		it never comes back.
 *
 * Processes that wait for each other leave the CPU free, and all of the
 * above goes on.  Once a second healthrun() has port/lockstat.c look for
 * them.  That resets nothing: the rest of the system may well be in use.
 *
 * Without progress for Stallms the tick writes the crash record, with the
 * registers of whoever held the CPU, and resets the chip.  Before the
 * console kproc exists the RTC watchdog (ota.c rwdtarm) bounds the boot.
 *
 * Crash record.  A panic, an exception, a stall or a reset by the
 * watchdog leaves one bounded record in RTC memory: fixed size, no heap,
 * no lock, no flash.  It outlives the reset of the core, not a power loss.
 * Alive is the breadcrumb for the case where no code runs at the end: the
 * tick keeps who was running, and the next boot makes the record of it.
 *
 * Deadlock record.  The waits that lockstat.c reports go to a record of
 * their own in the same memory (Locked), because whoever finds the machine
 * stuck restarts it, and that is no crash.  It holds the reports of one
 * boot; the first one of a later boot takes its place.
 *
 * Safe boot.  Boots counts the crashes in a row, each within Stables of
 * the boot.  From Nsafe on the boot is safe: no JIT, no radio, and user
 * space (sysinit, wmstart) skips the settings and the services.  From
 * Nhold on it first waits Holds.  A trial boot of an update needs none of
 * this: the bootloader goes back to the other slot at the first reset.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "ureg.h"

enum {
	/* RTC FAST memory, after the fault record of intr.c.  Words only. */
	BOOTSADDR	= 0x600FF500,
	ALIVEADDR	= 0x600FF540,
	CRASHADDR	= 0x600FF600,
	DEADADDR	= 0x600FF800,
	RECEND		= 0x600FFF00,

	BOOTSMAGIC	= 0x424F4F32,	/* "BOO2" */
	ALIVEMAGIC	= 0x414C4956,	/* "ALIV" */
	CRASHMAGIC	= 0x43525348,	/* "CRSH" */
	CRASHVER	= 1,
	DEADMAGIC	= 0x4C4F434B,	/* "LOCK" */
	DEADVER		= 1,
	PENDING		= 0x50454E44,	/* "PEND": the crash of this boot */

	Hwms		= 4000,		/* the tick stopped */
	Stallms		= 60000,	/* no progress */
	Slowms		= 5000,		/* no progress, worth counting */
	Bootsecs	= 120,		/* main() to healthstart() */
	Stables		= 300,		/* up this long: the crashes in a row are over */
	Nsafe		= 3,
	Nhold		= 6,
	Holds		= 600,

	Fradio		= 1<<0,		/* in the radio's bring-up */
	Fsafe		= 1<<1,		/* a safe boot */

	NVER		= 8,		/* words of text */
	NNAME		= 7,
	NMSG		= 32,
	NTRACE		= 12,
	NDEADWAIT	= 12,
};

typedef struct Boots Boots;
struct Boots {
	ulong	magic;
	ulong	pending;		/* PENDING: the boot ended in crashrecord */
	ulong	crashes;		/* in a row */
	ulong	ver[NVER];		/* of the kernel that counted */
	ulong	sum;
};

typedef struct Alive Alive;
struct Alive {
	ulong	magic;
	ulong	flags;
	ulong	ticks;
	ulong	pc;
	ulong	pid;
	ulong	proc[NNAME];
	ulong	op;
};

typedef struct Crash Crash;
struct Crash {
	ulong	magic;
	ulong	version;
	ulong	size;
	ulong	ver[NVER];		/* the kernel's version */
	ulong	kind;
	ulong	code;
	ulong	flags;
	ulong	crashes;		/* in a row before this one */
	ulong	uptime;			/* ms */
	ulong	ticks;
	ulong	pc, vaddr, ps;
	ulong	haveregs;
	ulong	a[16];
	ulong	pid;
	ulong	proc[NNAME];
	ulong	stackfree;		/* never used, bytes; ~0: not on a proc's stack */
	ulong	schedage, vmage;	/* ms without progress */
	ulong	steps;			/* of the Dis VM */
	ulong	op[NNAME];		/* critical operation under way */
	ulong	trace[NTRACE];		/* code addresses on the stack */
	ulong	msg[NMSG];
	ulong	sum;
};

typedef struct Deadwait Deadwait;
struct Deadwait {
	long	what;			/* Lockleft, Lockmore or the size of the circle */
	ulong	uptime;			/* ms, when it was seen */
	ulong	pid;
	ulong	proc[NNAME];
	ulong	pc;			/* where it waits */
	ulong	lock;			/* 0: the Dis VM */
	ulong	owner;			/* pid */
	ulong	ownerpc;		/* where that one took it */
};

typedef struct Locked Locked;
struct Locked {
	ulong	magic;
	ulong	version;
	ulong	size;
	ulong	ver[NVER];		/* the kernel's version */
	ulong	age;			/* boots since: 0 is the one that wrote it */
	ulong	nreport;
	ulong	nwait;			/* seen; the first NDEADWAIT are kept */
	Deadwait	w[NDEADWAIT];
	ulong	sum;
};

typedef char crashfits[DEADADDR + sizeof(Locked) <= RECEND &&
	CRASHADDR + sizeof(Crash) <= DEADADDR &&
	ALIVEADDR + sizeof(Alive) <= CRASHADDR &&
	BOOTSADDR + sizeof(Boots) <= ALIVEADDR ? 1 : -1];

#define	BOOTS	((volatile Boots*)BOOTSADDR)
#define	ALIVE	((volatile Alive*)ALIVEADDR)
#define	CRASH	((volatile Crash*)CRASHADDR)
#define	DEAD	((volatile Locked*)DEADADDR)

static char *kinds[] = {
[CrashPanic]	"panic",
[CrashTrap]	"exception",
[CrashVector]	"fatal vector",
[CrashSched]	"scheduler stalled",
[CrashVm]	"Dis VM stalled",
[CrashReset]	"watchdog reset",
};

extern ulong	dissteps;		/* port/dis.c */
extern int	disready(void);
extern int	cflag;
extern char	_stack_top[], _iram_start[], _iramhot_end[], _irom_start[], _irom_end[];

int	safeboot;
int	radioskip;		/* the radio's bring-up crashed the last boot */
int	radioinit;		/* the radio's bring-up is running */
int	lastbad;		/* the last boot ended in a crash or a watchdog */

static int	started;	/* healthstart: the progress is checked */
static int	crashing;
static ulong	progress;
static ulong	seenprogress, seensteps;
static ulong	schedseen, vmseen;	/* clockirqs at the last progress */
static ulong	schedmax, vmmax;	/* worst age, in ticks */
static ulong	nslow;
static int	slow;
static int	stable;
static ulong	stallticks = Stallms/(1000/HZ);

static ulong	wordsum(volatile ulong*, volatile ulong*);

static void
bootsum(void)
{
	BOOTS->sum = wordsum(&BOOTS->crashes, &BOOTS->sum);
}

static int
fatalreset(int cause)
{
	switch(cause){
	case 0x07:	/* TIMG0 */
	case 0x08:	/* TIMG1 */
	case 0x09:	/* RTC watchdog */
	case 0x0B:
	case 0x0D:
	case 0x10:
	case 0x11:
	case 0x12:	/* super watchdog */
	case 0x0F:	/* brownout */
		return 1;
	}
	return 0;
}

char*
resetname(int cause)
{
	switch(cause){
	case 0x01:	return "power on";
	case 0x03:
	case 0x0C:	return "software";
	case 0x05:	return "deep sleep";
	case 0x07:
	case 0x08:
	case 0x0B:
	case 0x11:	return "watchdog";
	case 0x09:
	case 0x0D:
	case 0x10:
	case 0x12:	return "boot watchdog";
	case 0x0F:	return "brownout";
	case 0x13:
	case 0x17:	return "glitch";
	case 0x15:
	case 0x16:	return "usb";
	}
	return "unknown";
}

/* text to and from RTC memory, a word at a time */
static void
putwords(volatile ulong *d, char *s, int nw)
{
	int i, j, end;
	ulong w;

	end = s == nil;
	for(i = 0; i < nw; i++){
		w = 0;
		for(j = 0; j < 4 && !end; j++){
			if(*s == 0 || i == nw-1 && j == 3)
				end = 1;
			else
				w |= (ulong)(uchar)*s++ << 8*j;
		}
		d[i] = w;
	}
}

static char*
getwords(char *buf, volatile ulong *s, int nw)
{
	int i, c;

	for(i = 0; i < 4*nw - 1; i++){
		c = s[i/4] >> 8*(i%4) & 0xFF;
		if(c == 0)
			break;
		buf[i] = c < ' ' || c >= 0x7F ? '.' : c;
	}
	buf[i] = 0;
	return buf;
}

static ulong
wordsum(volatile ulong *p, volatile ulong *e)
{
	ulong s;

	for(s = 0x5A5A5A5A; p < e; p++)
		s = (s << 1 | s >> 31) ^ *p;
	return s;
}

static int
crashok(void)
{
	volatile Crash *c = CRASH;

	return c->magic == CRASHMAGIC && c->version == CRASHVER &&
		c->size == sizeof(Crash) && c->sum == wordsum(&c->version, &c->sum);
}

static int
deadok(void)
{
	volatile Locked *d = DEAD;

	return d->magic == DEADMAGIC && d->version == DEADVER &&
		d->size == sizeof(Locked) && d->sum == wordsum(&d->version, &d->sum);
}

/*
 * A wait that cannot end (port/lockstat.c).  As in crashrecord, nothing
 * here may sleep, lock or allocate.
 */
void
lockrecord(int what, ulong pid, char *name, ulong pc, ulong lock, ulong owner, ulong ownerpc)
{
	volatile Locked *d = DEAD;
	volatile Deadwait *w;
	int i, s;

	s = splhi();
	if(!deadok() || d->age != 0){
		d->magic = 0;
		for(i = 1; i < sizeof(Locked)/sizeof(ulong); i++)
			((volatile ulong*)d)[i] = 0;
		d->version = DEADVER;
		d->size = sizeof(Locked);
		putwords(d->ver, kernversion(), NVER);
	}
	d->magic = 0;
	if(what != Lockmore)
		d->nreport++;
	if(d->nwait < NDEADWAIT){
		w = &d->w[d->nwait];
		w->what = what;
		w->uptime = clockok ? (ulong)(clockus64()/1000) : 0;
		w->pid = pid;
		putwords(w->proc, name, NNAME);
		w->pc = pc;
		w->lock = lock;
		w->owner = owner;
		w->ownerpc = ownerpc;
	}
	d->nwait++;
	d->sum = wordsum(&d->version, &d->sum);
	d->magic = DEADMAGIC;		/* last: half a record has no magic */
	splx(s);
}

/*
 * A critical operation starts (a constant string) or ends (nil).  Its
 * name goes straight to the breadcrumb: the tick may never see it.
 */
void
healthop(char *s)
{
	ALIVE->op = (ulong)s;
}

static char*
opname(ulong op)
{
	return op >= 0x3FC88000 && op < (ulong)_stack_top ? (char*)op : nil;
}

static int
iscode(ulong v)
{
	return v >= (ulong)_iram_start && v < (ulong)_iramhot_end ||
		v >= (ulong)_irom_start && v < (ulong)_irom_end;
}

/* kernel stack never used, in bytes (port/proc.c fills it and guards its end) */
ulong
stackfree(Proc *p)
{
	if(p->kstack == nil)
		return 0;
	return KSTACK - stackused((ulong*)p->kstack, KSTACK/sizeof(ulong));
}

/*
 * The crash record.  Nothing here may fault, sleep, lock or allocate.
 * `a' are the sixteen registers, or nil: then sp is this function's.
 * A second crash inside the first resets at once.
 */
void
crashrecord(int kind, ulong code, ulong pc, ulong vaddr, ulong ps, ulong *a, char *msg)
{
	volatile Crash *c = CRASH;
	volatile Boots *b = BOOTS;
	ulong sp, top, *s;
	int i, n;

	splhi();
	if(crashing++)
		hardreset();
	b->pending = PENDING;
	wdtarm(2*Hwms);		/* healthtick feeds it no more: bounds the printing */

	c->magic = 0;
	c->version = CRASHVER;
	c->size = sizeof(Crash);
	putwords(c->ver, kernversion(), NVER);
	c->kind = kind;
	c->code = code;
	c->flags = (radioinit ? Fradio : 0) | (safeboot ? Fsafe : 0);
	c->crashes = b->crashes;
	c->uptime = clockok ? (ulong)(clockus64()/1000) : 0;
	c->ticks = m->ticks;
	c->pc = pc;
	c->vaddr = vaddr;
	c->ps = ps;
	c->haveregs = a != nil;
	for(i = 0; i < 16; i++)
		c->a[i] = a != nil ? a[i] : 0;
	sp = a != nil ? a[1] : (ulong)&sp;
	c->schedage = (clockirqs - schedseen)*(1000/HZ);
	c->vmage = (clockirqs - vmseen)*(1000/HZ);
	c->steps = dissteps;
	putwords(c->op, ALIVE->magic == ALIVEMAGIC ? opname(ALIVE->op) : nil, NNAME);
	putwords(c->msg, msg, NMSG);

	top = 0;
	c->pid = 0;
	c->stackfree = ~0UL;
	if(up != nil){
		c->pid = up->pid;
		putwords(c->proc, up->text, NNAME);
		if(up->kstack != nil && sp >= (ulong)up->kstack && sp < (ulong)up->kstack + KSTACK){
			top = (ulong)up->kstack + KSTACK;
			c->stackfree = stackfree(up);
		}
	}else
		putwords(c->proc, started ? "scheduler" : "boot", NNAME);
	if(top == 0 && sp < (ulong)_stack_top && sp >= (ulong)_stack_top - KSTACK_RESERVE)
		top = (ulong)_stack_top;
	n = 0;
	if(top != 0)
		for(s = (ulong*)(sp & ~3UL); (ulong)s < top && n < NTRACE; s++)
			if(iscode(*s))
				c->trace[n++] = *s;
	for(; n < NTRACE; n++)
		c->trace[n] = 0;

	c->sum = wordsum(&c->version, &c->sum);
	c->magic = CRASHMAGIC;		/* last: half a record has no magic */
}

void
hardreset(void)
{
	splhi();
	*(volatile ulong*)0x60008000 |= 1UL<<31;	/* RTC_CNTL_SW_SYS_RST */
	for(;;)
		;
}

/* after the message: time for the console to drain, then the reset */
void
crashreset(void)
{
	splhi();
	intrputs("\ncrash: recorded; resetting\n");
	microdelay(500000);
	hardreset();
}

/* devcons.c panic(), with the message, before it prints anything */
static void
panicrecord(char *msg, ulong pc)
{
	crashrecord(CrashPanic, 0, pc, 0, 0, nil, msg);
}

/*
 * The tick (clock.c clockintr), interrupts masked: check the progress and
 * feed the watchdog.  No print and no lock here.
 */
void
healthtick(Ureg *ur)
{
	volatile Alive *v = ALIVE;
	static Proc *last;
	ulong a[16], age;
	int kind;

	if(crashing)
		return;
	v->ticks = clockirqs;
	v->pc = ur->pc;
	v->flags = (radioinit ? Fradio : 0) | (safeboot ? Fsafe : 0);
	if(up != last || up != nil && v->pid != up->pid){
		last = up;
		v->pid = up != nil ? up->pid : 0;
		putwords(v->proc, up != nil ? up->text : "scheduler", NNAME);
	}
	if(!started)
		return;

	if(dissteps != seensteps || !disready()){
		if(dissteps != seensteps)
			progress++;
		seensteps = dissteps;
		vmseen = clockirqs;
	}
	if(progress != seenprogress){
		seenprogress = progress;
		schedseen = clockirqs;
		slow = 0;
	}
	age = clockirqs - vmseen;
	if(age > vmmax)
		vmmax = age;
	kind = age > stallticks ? CrashVm : 0;
	age = clockirqs - schedseen;
	if(age > schedmax)
		schedmax = age;
	if(age > Slowms/(1000/HZ) && !slow){
		slow = 1;
		nslow++;
	}
	if(age > stallticks)
		kind = CrashSched;
	if(kind == 0){
		wdtfeed();
		return;
	}

	a[0] = ur->a0; a[1] = ur->a1; a[2] = ur->a2; a[3] = ur->a3;
	a[4] = ur->a4; a[5] = ur->a5; a[6] = ur->a6; a[7] = ur->a7;
	a[8] = ur->a8; a[9] = ur->a9; a[10] = ur->a10; a[11] = ur->a11;
	a[12] = ur->a12; a[13] = ur->a13; a[14] = ur->a14; a[15] = ur->a15;
	crashrecord(kind, 0, ur->pc, 0, ur->ps, a, nil);
	intrputs("\n*** ");
	intrputs(kinds[kind]);
	intrputs(": pc=");
	intrhexputs(ur->pc);
	if(up != nil){
		intrputs(" proc=");
		intrputs(up->text);
	}
	crashreset();
}

/* the console kproc, at every turn (uart.c) */
void
healthrun(void)
{
	static ulong lastlook;

	progress++;
	if(started && clockirqs - lastlook >= HZ){
		lastlook = clockirqs;
		lockwatch();
	}
	if(started && !stable && clockirqs > Stables*HZ){
		stable = 1;
		BOOTS->crashes = 0;
		bootsum();
	}
}

/* work done by something that holds the CPU for long (flashwr.c) */
void
healthprogress(void)
{
	progress++;
	if(!started && !otaontrial())
		rwdtarm(Bootsecs);
}

/*
 * For the computations that last (libsec's search for primes takes
 * minutes): let the others run.
 */
static void
politeyield(void)
{
	if(up != nil && up->state == Running && islo() && anyready())
		sched();
}

/*
 * The same for libsec's curves (a P-384 signature check takes 0.8 s) and
 * libmp's exponentiation (RSA, primes), which call this every few ms: one
 * event may take several switches among the others, so they do not wait a
 * tick for each.  But when they kept the CPU for a tick's time (a program
 * that never sleeps, see yieldtick), the computation has the rest of this
 * tick.  Not inside the radio's code, which computes WPA3's curves between
 * two frames.
 */
static void
politeshare(void)
{
#ifdef WIFI
	extern int wifi_win_active(void);
#endif
	static ulong mine;	/* the tick a computation keeps */
	uvlong t;

#ifdef WIFI
	if(wifi_win_active())
		return;
#endif
	if(m->ticks == mine || !anyready())
		return;
	t = perfnowus();
	politeyield();
	if(perfnowus() - t >= 1000000/HZ)
		mine = m->ticks;
}

/* first thing in main(): bounds the boot */
void
healthboot(void)
{
	rwdtarm(Bootsecs);
}

/*
 * main(), once print works and before the radio and the VM: why did the
 * last boot end, and what kind of boot is this one?
 */
void
healthinit(void)
{
	volatile Boots *b = BOOTS;
	volatile Alive *v = ALIVE;
	volatile Crash *c = CRASH;
	volatile Locked *d = DEAD;
	extern void (*panichook)(char*, ulong);
#ifdef KEYRING
	extern void (*primeyield)(void), (*curveyield)(void), (*mpyield)(void);
#endif
	char buf[4*NMSG], ver[4*NVER], pver[4*NVER];
	int cause, i, fresh;
	ulong flags;

	panichook = panicrecord;
#ifdef KEYRING
	primeyield = politeyield;
	curveyield = politeshare;
	mpyield = politeshare;
#endif
	cause = resetcause();
	putwords((ulong*)buf, kernversion(), NVER);
	getwords(ver, (ulong*)buf, NVER);

	if(b->magic != BOOTSMAGIC || cause == 0x01 ||
	   b->sum != wordsum(&b->crashes, &b->sum)){
		b->magic = BOOTSMAGIC;
		b->crashes = 0;
		if(cause == 0x01)
			b->pending = 0;
		putwords(b->ver, kernversion(), NVER);
	}
	fresh = b->pending == PENDING;
	b->pending = 0;
	flags = 0;
	if(fresh){
		if(crashok())
			flags = c->flags;
	}else if(fatalreset(cause)){
		/* no code ran at the end: the record comes from the breadcrumb */
		c->magic = 0;
		c->version = CRASHVER;
		for(i = 2; i < sizeof(Crash)/sizeof(ulong); i++)
			((volatile ulong*)c)[i] = 0;
		c->size = sizeof(Crash);
		for(i = 0; i < NVER; i++)
			c->ver[i] = b->ver[i];
		c->kind = CrashReset;
		c->code = cause;
		c->crashes = b->crashes;
		c->stackfree = ~0UL;
		putwords(c->msg, resetname(cause), NMSG);
		if(v->magic == ALIVEMAGIC){
			flags = v->flags;
			c->flags = v->flags;
			c->ticks = v->ticks;
			c->uptime = v->ticks*(1000/HZ);
			c->pc = v->pc;
			c->pid = v->pid;
			for(i = 0; i < NNAME; i++)
				c->proc[i] = v->proc[i];
			/* a constant of the same kernel is where it was */
			getwords(pver, b->ver, NVER);
			if(strcmp(pver, ver) == 0)
				putwords(c->op, opname(v->op), NNAME);
		}
		c->sum = wordsum(&c->version, &c->sum);
		c->magic = CRASHMAGIC;
	}
	lastbad = fresh || fatalreset(cause);
	if(deadok()){
		d->age++;
		d->sum = wordsum(&d->version, &d->sum);
	}

	getwords(pver, b->ver, NVER);
	if(lastbad && strcmp(pver, ver) == 0)
		b->crashes++;
	else
		b->crashes = 0;		/* a clean restart, or another kernel */
	putwords(b->ver, kernversion(), NVER);
	bootsum();
	v->magic = ALIVEMAGIC;
	v->ticks = 0;
	v->pc = 0;
	v->op = 0;
	v->flags = 0;
	v->pid = 0;
	putwords(v->proc, "boot", NNAME);

	safeboot = b->crashes >= Nsafe;
	radioskip = safeboot || lastbad && (flags & Fradio);
	if(safeboot)
		cflag = 0;		/* no JIT */

	print("health: reset 0x%x (%s), %lud crashes in a row%s\n",
		cause, resetname(cause), b->crashes, safeboot ? ": safe boot" : "");
	if(lastbad && !crashok())
		print("health: the last boot ended in a crash; the record is not whole\n");
	else if(lastbad){
		print("health: the last boot ended in a crash: %s%s%s pc %#lux proc %s (/dev/crashlog)\n",
			c->kind < nelem(kinds) && kinds[c->kind] != nil ? kinds[c->kind] : "?",
			c->msg[0] != 0 ? ": " : "", getwords(buf, c->msg, NMSG), c->pc, getwords(pver, c->proc, NNAME));
	}
	if(deadok() && d->age == 1)
		print("health: deadlocks in the last boot: %lud (/dev/crashlog)\n",
			d->nreport);
	if(b->crashes >= Nhold){
		print("health: too many crashes: waiting %d s before going on\n", Holds);
		for(i = 0; i < Holds; i++){
			delay(1000);
			rwdtarm(Bootsecs);
		}
	}
}

/* kdemoproc, with the console kproc created: from here on the tick checks */
void
healthstart(void)
{
	int s;

	s = splhi();
	seenprogress = progress;
	seensteps = dissteps;
	schedseen = vmseen = clockirqs;
	started = 1;
	wdtarm(Hwms);
	splx(s);
	if(!otaontrial())
		rwdtoff();
	print("health: watchdog on (%d ms without the tick, %d s without progress)\n",
		Hwms, Stallms/1000);
}

/*
 * #h: /dev/health, /dev/crashlog, /dev/stackstat, /dev/lockstat, read only.
 */
enum {
	Qdir,
	Qhealth,
	Qcrashlog,
	Qstackstat,
	Qlockstat,
	Qtest,
};

static Dirtab healthtab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"health",	{Qhealth, 0},		0,	0444,
	/* registers and stack addresses: the owner's */
	"crashlog",	{Qcrashlog, 0},		0,	0400,
	"stackstat",	{Qstackstat, 0},	0,	0444,
	"lockstat",	{Qlockstat, 0},		0,	0400,	/* addresses too */
#ifdef FAULTTEST
	"healthtest",	{Qtest, 0},		0,	0600,
#endif
};

static char*
crashstr(char *p, char *e)
{
	volatile Crash *c = CRASH;
	char buf[4*NMSG];
	int i;

	if(!crashok())
		return p;
	p = seprint(p, e, "crash: %s\n",
		c->kind < nelem(kinds) && kinds[c->kind] != nil ? kinds[c->kind] : "?");
	p = seprint(p, e, "when: %s\n", lastbad ? "the last boot ended in it" : "an earlier boot");
	p = seprint(p, e, "kernel: %s\n", getwords(buf, c->ver, NVER));
	if(c->msg[0] != 0)
		p = seprint(p, e, "message: %s\n", getwords(buf, c->msg, NMSG));
	p = seprint(p, e, "code: %#lux\nuptime: %lud ms, tick %lud\n", c->code, c->uptime, c->ticks);
	p = seprint(p, e, "boot: %s%s, %lud crashes in a row before\n",
		c->flags & Fsafe ? "safe" : "normal",
		c->flags & Fradio ? ", starting the radio" : "", c->crashes);
	p = seprint(p, e, "proc: %lud %s", c->pid, getwords(buf, c->proc, NNAME));
	if(c->stackfree != ~0UL)
		p = seprint(p, e, ", stack free %lud", c->stackfree);
	p = seprint(p, e, "\npc: %#.8lux vaddr %#.8lux ps %#.8lux\n", c->pc, c->vaddr, c->ps);
	if(c->op[0] != 0)
		p = seprint(p, e, "during: %s\n", getwords(buf, c->op, NNAME));
	if(c->kind != CrashReset)
		p = seprint(p, e, "progress: scheduler %lud ms ago, VM %lud ms ago, %lud steps\n",
			c->schedage, c->vmage, c->steps);
	if(c->haveregs)
		for(i = 0; i < 16; i++)
			p = seprint(p, e, "%sa%d %#.8lux%s", i%4 == 0 ? "regs: " : " ",
				i, c->a[i], i%4 == 3 ? "\n" : "");
	if(c->trace[0] != 0){
		p = seprint(p, e, "stack:");
		for(i = 0; i < NTRACE && c->trace[i] != 0; i++)
			p = seprint(p, e, " %#.8lux", c->trace[i]);
		p = seprint(p, e, "\n");
	}
	return p;
}

static char*
deadstr(char *p, char *e)
{
	volatile Locked *d = DEAD;
	volatile Deadwait *w;
	char buf[4*NVER], lock[24];
	int i, n;

	if(!deadok())
		return p;
	p = seprint(p, e, "deadlocks: %lud\nwhen: %s\nkernel: %s\n", d->nreport,
		d->age == 0 ? "this boot" : d->age == 1 ? "the last boot" : "an earlier boot",
		getwords(buf, d->ver, NVER));
	n = d->nwait < NDEADWAIT ? d->nwait : NDEADWAIT;
	for(i = 0; i < n; i++){
		w = &d->w[i];
		if(w->what == Lockleft)
			p = seprint(p, e, "at %lud ms: a lock was left by a process that ended\n", w->uptime);
		else if(w->what == 1)
			p = seprint(p, e, "at %lud ms: a process waits for itself\n", w->uptime);
		else if(w->what != Lockmore)
			p = seprint(p, e, "at %lud ms: %ld processes wait for each other\n", w->uptime, w->what);
		if(w->lock == 0)
			strcpy(lock, "the Dis VM");
		else
			snprint(lock, sizeof lock, "lock %#.8lux", w->lock);
		p = seprint(p, e, "%lud %s waits at %#.8lux for %s, taken by %lud at %#.8lux\n",
			w->pid, getwords(buf, w->proc, NNAME), w->pc, lock, w->owner, w->ownerpc);
	}
	if(d->nwait > n)
		p = seprint(p, e, "%lud more waits not kept\n", d->nwait - n);
	return p;
}

/* one key=value line per subject, as /dev/power */
static char*
healthstr(char *p, char *e)
{
	ulong su, st, pu, pt, f, low, sage, vage;
	int i, s, cause;
	char *name;
	Proc *q;

	cause = resetcause();
	p = seprint(p, e, "boot=%s crashes=%lud crash=%s reset=0x%x cause='%s' uptime=%ludms\n",
		safeboot ? "safe" : "normal", BOOTS->crashes,
		!crashok() ? "none" : lastbad ? "last" : "old",
		cause, resetname(cause), (ulong)(clockus64()/1000));
	s = splhi();
	sage = clockirqs - schedseen;
	vage = clockirqs - vmseen;
	splx(s);
	p = seprint(p, e, "watchdog=%s tick=%d stall=%lud slow=%lud schedage=%lud schedmax=%lud\n",
		started ? "on" : "off", Hwms, stallticks*(1000/HZ), nslow,
		sage*(1000/HZ), schedmax*(1000/HZ));
	p = seprint(p, e, "vm=%s vmage=%lud vmmax=%lud steps=%lud\n",
		disready() ? "busy" : "idle", vage*(1000/HZ), vmmax*(1000/HZ), dissteps);
	low = ~0UL;
	name = "";
	for(i = 0; i < conf.nproc; i++){
		q = proctab(i);
		if(q->state == Dead)
			continue;
		f = stackfree(q);
		if(f < low){
			low = f;
			name = q->text;
		}
	}
	p = seprint(p, e, "procs=%d/%lud qlocked=%d stackfree=%lud stackproc='%s' deadlog=%s deadlocks=%lud\n",
		nprocs(), conf.nproc, nqlocked(), low, name,
		!deadok() ? "none" : DEAD->age == 0 ? "this" : DEAD->age == 1 ? "last" : "old", ndeadlock);
	memstat(&su, &st, &pu, &pt);
	return seprint(p, e, "sram=%lud/%lud psram=%lud/%lud\n", su, st, pu, pt);
}

static char*
stackstr(char *p, char *e)
{
	Proc *q;
	int i, n;

	for(i = 0; i < conf.nproc; i++){
		q = proctab(i);
		if(q->state != Dead)
			p = seprint(p, e, "%5lud %-14s %5d %5lud\n",
				q->pid, q->text, KSTACK, stackfree(q));
	}
	i = bootstackused(&n);
	p = seprint(p, e, "%5d %-14s %5d %5d\n", 0, "boot", n, n - i);
	return p;
}

#ifdef FAULTTEST
/*
 * The faults of scripts/healthtest-qemu.py, never in a release:
 *   stall ms	the limit without progress
 *   trap	a load from an address that is not there
 *   spin	hold the CPU, interrupts on
 *   mask	hold the CPU, interrupts off
 *   vm		hold the Dis VM, asleep
 *   busy ms	hold the CPU, but making progress as a flash erase does
 *   stable	the crashes in a row are over
 *   nomem n [m [max]]	refuse the nth allocation of the kernel from now, and
 *		then every mth, max of them (nomem 0: no more).  A
 *		read says how many are left to the next one, how many were
 *		refused, and how many kernel stacks are in the heap
 *   stack	break the guard of its own stack, as an overflow does
 *   deep	recursion without end, until the guard is found broken
 *   bootstack	break the guard of the boot stack
 *   cross	two processes, each with the lock the other wants, and a
 *		third that waits for the first
 *   ring n	n processes, each with a lock the next one wants
 *   self	a process that takes the same lock twice
 *   left	a process that ends with a lock, and two that want it
 *   reader	a reader that comes back while a writer waits for it
 *   vmlock	who runs the Dis VM wants a lock, and who has it wants the VM
 *   slow ms	no fault: a lock held that long by a process asleep, two
 *		that wait for it, and readers and a writer that take turns
 *   clock s	every clock goes s seconds ahead (clock.c clockjump)
 */
extern void	clockjump(ulong);
extern int	heapstacks(void);	/* port/proc.c */
extern int	mallocfailat, mallocfailevery, mallocfailmax, mallocfails;	/* port/alloc.c */

static int
deeper(int n)
{
	volatile uchar b[64];

	b[n&63] = n;
	delay(1);
	return deeper(n+1) + b[n&63];
}

static QLock	ta, tb;
static RWlock	trw;
static ulong	tslow;
static Ref	tdone;

static void
nap(ulong ms)
{
	tsleep(&up->sleep, return0, nil, ms);
}

/* take one lock, and a moment later the other */
static void
tcross(void *a)
{
	QLock *q;

	q = a;
	qlock(q);
	nap(200);
	qlock(q == &ta ? &tb : &ta);
	pexit("", 0);
}

typedef struct Ring Ring;
struct Ring {
	QLock	*mine, *next;
};

static void
tring(void *a)
{
	Ring *r;

	r = a;
	qlock(r->mine);
	nap(500);
	qlock(r->next);
	pexit("", 0);
}

static void
ring(int n)
{
	QLock *q;
	Ring *r;
	int i;

	if(n < 2 || n > 32)
		error(Ebadctl);
	/* never freed: the processes stay there */
	q = smalloc(n*sizeof(QLock));
	r = smalloc(n*sizeof(Ring));
	for(i = 0; i < n; i++){
		r[i].mine = &q[i];
		r[i].next = &q[(i+1)%n];
		kproc("ring", tring, &r[i], 0);
	}
}

static void
twant(void *a)
{
	nap(100);
	qlock(a);
	qunlock(a);
	incref(&tdone);
	pexit("", 0);
}

static void
tself(void*)
{
	qlock(&ta);
	qlock(&ta);
	pexit("", 0);
}

static void
tleft(void*)
{
	qlock(&ta);
	pexit("", 0);
}

static void
treader(void*)
{
	rlock(&trw);
	nap(200);
	rlock(&trw);
	pexit("", 0);
}

static void
twriter(void*)
{
	nap(100);
	wlock(&trw);
	wunlock(&trw);
	pexit("", 0);
}

static void
tvm(void*)
{
	qlock(&ta);
	nap(200);
	acquire();
	pexit("", 0);
}

static void
tslowhold(void*)
{
	qlock(&ta);
	nap(tslow);
	qunlock(&ta);
	incref(&tdone);
	pexit("", 0);
}

/* readers and writers for as long as that, none of them stuck */
static void
tturns(void *a)
{
	ulong t;

	for(t = 0; t < tslow; t += 50){
		if(a != nil){
			wlock(&trw);
			nap(20);
			wunlock(&trw);
			nap(30);
		}else{
			rlock(&trw);
			nap(50);
			runlock(&trw);
		}
	}
	incref(&tdone);
	pexit("", 0);
}

static void
locktest(char *s, ulong t)
{
	if(strcmp(s, "cross") == 0){
		kproc("cross1", tcross, &ta, 0);
		kproc("cross2", tcross, &tb, 0);
		kproc("behind", twant, &ta, 0);
	}else if(strcmp(s, "ring") == 0)
		ring(t);
	else if(strcmp(s, "self") == 0)
		kproc("self", tself, nil, 0);
	else if(strcmp(s, "left") == 0){
		kproc("left", tleft, nil, 0);
		kproc("want1", twant, &ta, 0);
		kproc("want2", twant, &ta, 0);
	}else if(strcmp(s, "reader") == 0){
		kproc("reader", treader, nil, 0);
		kproc("writer", twriter, nil, 0);
	}else if(strcmp(s, "vmlock") == 0){
		kproc("wantsvm", tvm, nil, 0);
		nap(50);
		acquire();	/* as `vm' does */
		nap(500);
		qlock(&ta);
	}else if(strcmp(s, "slow") == 0){
		tslow = t;
		tdone.ref = 0;
		kproc("holds", tslowhold, nil, 0);
		kproc("want1", twant, &ta, 0);
		kproc("want2", twant, &ta, 0);
		kproc("reads1", tturns, nil, 0);
		kproc("reads2", tturns, nil, 0);
		kproc("writes", tturns, &trw, 0);
		while(tdone.ref < 6)
			nap(100);
		print("healthtest: slow done\n");
	}else
		error(Ebadctl);
}

static void
healthtest(char *s)
{
	ulong t;
	char *f[4];
	int nf;

	nf = getfields(s, f, nelem(f), 1, " \t\r\n");
	if(nf < 1)
		error(Ebadctl);
	t = nf > 1 ? strtoul(f[1], nil, 0) : 0;
	if(strcmp(f[0], "stall") == 0 && t >= 1000)
		stallticks = t/(1000/HZ);
	else if(strcmp(f[0], "trap") == 0)
		asm volatile("ill");
	else if(strcmp(f[0], "spin") == 0)
		for(;;)
			;
	else if(strcmp(f[0], "mask") == 0){
		healthop("test: masked");
		splhi();
		for(;;)
			;
	}else if(strcmp(f[0], "vm") == 0){
		/* the write was called without the VM: take it and sleep */
		acquire();
		for(;;)
			tsleep(&up->sleep, return0, nil, 1000);
	}else if(strcmp(f[0], "busy") == 0){
		for(; t >= 100; t -= 100){
			delay(100);
			healthprogress();
		}
		print("healthtest: busy done\n");
	}else if(strcmp(f[0], "stack") == 0)
		((ulong*)up->kstack)[2] = 0;
	else if(strcmp(f[0], "deep") == 0)
		deeper(0);
	else if(strcmp(f[0], "clock") == 0)
		clockjump(t);
	else if(strcmp(f[0], "bootstack") == 0)
		*(ulong*)(DRAM_TOP - KSTACK_RESERVE) = 0;
	else if(strcmp(f[0], "nomem") == 0){
		mallocfailat = 0;
		mallocfailevery = nf > 2 ? strtoul(f[2], nil, 0) : 0;
		mallocfailmax = nf > 3 ? strtoul(f[3], nil, 0) : 0;
		mallocfails = 0;
		mallocfailat = t;
	}else if(strcmp(f[0], "stable") == 0)
		BOOTS->crashes = 0;
	else
		locktest(f[0], t);
}
#endif

static Chan*
healthattach(char *spec)
{
	return devattach('h', spec);
}

static Walkqid*
healthwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, healthtab, nelem(healthtab), devgen);
}

static int
healthstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, healthtab, nelem(healthtab), devgen);
}

static Chan*
healthopen(Chan *c, int omode)
{
	return devopen(c, omode, healthtab, nelem(healthtab), devgen);
}

static void
healthclose(Chan *c)
{
	USED(c);
}

static long
healthread(Chan *c, void *va, long n, vlong off)
{
	char *b, *e;
	Lockstat *l;
	int size;

	if(c->qid.type & QTDIR)
		return devdirread(c, va, n, healthtab, nelem(healthtab), devgen);
	size = 1600;
	if((ulong)c->qid.path == Qcrashlog)
		size = 4096;
	if((ulong)c->qid.path == Qstackstat)
		size = 40*(conf.nproc+1) + 1;
	if((ulong)c->qid.path == Qlockstat)
		size = 128*conf.nproc + 1;
	b = smalloc(size);
	if(waserror()){
		free(b);
		nexterror();
	}
	e = b + size;
	b[0] = 0;
	switch((ulong)c->qid.path){
	case Qhealth:
		healthstr(b, e);
		break;
	case Qcrashlog:
		deadstr(crashstr(b, e), e);
		break;
	case Qstackstat:
		stackstr(b, e);
		break;
	case Qlockstat:
		if((l = lockstatalloc()) == nil)
			error(Enomem);
		lockstatstr(l, b, e);
		free(l);
		break;
#ifdef FAULTTEST
	case Qtest:
		snprint(b, size, "%d %d %d\n", mallocfailat, mallocfails, heapstacks());
		break;
#endif
	}
	n = readstr(off, va, n, b);
	poperror();
	free(b);
	return n;
}

static long
healthwrite(Chan *c, void *va, long n, vlong off)
{
#ifdef FAULTTEST
	char buf[32];

	if((ulong)c->qid.path == Qtest){
		if(n >= sizeof buf)
			error(Ebadctl);
		memmove(buf, va, n);
		buf[n] = 0;
		healthtest(buf);
		return n;
	}
#endif
	USED(c); USED(va); USED(off);
	error(Ebadusefd);
	return 0;
}

Dev healthdevtab = {
	'h',
	"health",

	devreset,
	devinit,
	devshutdown,
	healthattach,
	healthwalk,
	healthstat,
	healthopen,
	devcreate,
	healthclose,
	healthread,
	devbread,
	healthwrite,
	devbwrite,
	devremove,
	devwstat,
};
