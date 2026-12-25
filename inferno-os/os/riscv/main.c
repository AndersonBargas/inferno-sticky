/*
 * RV32 kernel start: memory, the first process, the name space.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "version.h"

/* as in ../esp32s3/main.c: sysinit applies /data/config, then wm or sh */
#ifndef INITMOD
#define	INITMOD	"/dis/sysinit.dis"
#endif
#define	FALLBACKMOD	"/dis/sh.dis"

#ifndef KERNREV
#define	KERNREV	"unknown"
#endif

Mach	Mach0;
Mach	*m = &Mach0;
Proc	*up;
Conf	conf;

ulong	kerndate;
int	consoleprint = 1;
char	*eve = "inferno";
int	cflag;				/* no JIT yet: nojit.c */
int	keepbroken;

/*
 * With a few hundred KB (an ESP32-S31 without its PSRAM) the shell is the
 * init, and /net stays empty: attaching the IP stack takes 52 KB.
 */
static int	smallmem;

static ulong	bank0bytes, bank1bytes;	/* xinit() rewrites npage0/1 */

extern	void	quotefmtinstall(void);

char*
kernversion(void)
{
	return "inferno " KERNREV;
}

void
confinit(void)
{
	ulong mem;

	machmem(&conf);
	bank0bytes = conf.npage0*BY2PG;
	bank1bytes = conf.npage1*BY2PG;
	conf.npage = conf.npage0 + conf.npage1;
	mem = conf.npage*BY2PG;
	smallmem = mem < 4*1024*1024;
	conf.ialloc = mem/16;	/* as esp32s3/main.c: received frames not yet read */
	/* a Proc costs ~3 KB, and its KSTACK once created */
	conf.nproc = smallmem ? 12 : 128;
	conf.nmach = 1;
}

static void
poolsizeinit(void)
{
	ulong nb;
	int chunk;

	nb = conf.npage*BY2PG;
	chunk = smallmem ? 8*1024 : 64*1024;
	/*
	 * Always a separate heapmem, however tight the memory: the Dis
	 * collector walks it and takes every block for a Heap.  With one
	 * pool for both it calls through the contents of kernel blocks.
	 */
	poolsize(mainmem, nb, 0);
	poolsize(heapmem, nb, 0);
	poolsize(imagmem, 2*1024*1024, 0);
	poolsetchunk(mainmem, chunk);
	poolsetchunk(heapmem, chunk);
	poolsetchunk(imagmem, 16*1024);
}

extern char	_bss_end[], _stack_top[];

void
main(void)
{
	machearly();
	bootstackinit((ulong*)_bss_end, (ulong*)_stack_top);
	memset(m, 0, sizeof(Mach));
	conf.nmach = 1;
	confinit();
	xinit();
	poolinit();
	poolsizeinit();
	uartinstall();
	printinit();
	quotefmtinstall();
	print("\nInferno\n%s: %s, %lud KB free\n", machname, kernversion(),
		(bank0bytes+bank1bytes)/1024);
	machinit();
	clockinit();
	rootfsinit();
	links();
	procinit();
	userinit();
	schedinit();
}

void
exit(int inpanic)
{
	USED(inpanic);
	splhi();
	for(;;)
		__asm__ __volatile__("wfi");
}

void
reboot(void)
{
	splhi();
	machreboot();
	for(;;)
		;
}

void
halt(void)
{
	exit(0);
}

void
dumpstack(void)
{
}

static void
bindat(char *dev, char *dir, int flag)
{
	if(kbind(dev, dir, flag) < 0)
		print("bind %s %s: %s\n", dev, dir, up->env->errstr);
}

/* a board with devices of its own starts them here, in the first process */
__attribute__((weak)) void
boardinit(void)
{
}

static void
initproc(void *arg)
{
	Osenv *o;

	USED(arg);
	chandevreset();
	chandevinit();

	o = up->env;
	o->pgrp->slash = namec("#/", Atodir, 0, 0);
	cnameclose(o->pgrp->slash->name);
	o->pgrp->slash->name = newcname("/");
	o->pgrp->dot = cclone(o->pgrp->slash);

	bindat("#c", "/dev", MREPL);
	bindat("#p", "/prog", MREPL);
	bindat("#s", "/chan", MREPL);
	bindat("#e", "/env", MREPL);
	if(!smallmem)
		bindat("#I", "/net", MAFTER);
#ifdef ETHER
		bindat("#l", "/net", MAFTER);
#endif
	ramfsinit();
	datafsinit();
	bindat("#R", "/tmp", MREPL|MCREATE);
	bindat("#P", "/data", MREPL|MCREATE);
	bindat("#d", "/fd", MREPL);
#ifdef DISPLAY
	bindat("#m", "/dev", MAFTER);	/* sysinit binds #i */
#endif
#ifdef BOARDDEV
	bindat("#B", "/dev", MAFTER);
#endif
	kproc("uart", uartkproc, nil, 0);
	boardinit();
	disinit(rootfsfull && !smallmem ? INITMOD : FALLBACKMOD);
	panic("disinit returned");
}

/* a kproc must not return: say which one did, and give its slot back */
void
kprocreturn(void *fn)
{
	USED(fn);	/* the stack slot it comes from was reused by now */
	print("kproc: %s returned; process ended\n", up->text);
	pexit("", 0);
}

/* leave func and arg where kproctramp (l.S) takes them */
void
kprocchild(Proc *p, void (*func)(void*), void *arg)
{
	ulong *sp;

	sp = (ulong*)((((ulong)p->kstack + KSTACK) & ~15UL) - 16);
	sp[0] = (ulong)func;
	sp[1] = (ulong)arg;
	p->sched.pc = (ulong)kproctramp;
	p->sched.sp = (ulong)sp;
}

void
userinit(void)
{
	Proc *p;
	Osenv *o;

	p = newproc();
	o = p->env;
	o->fgrp = newfgrp(nil);
	o->pgrp = newpgrp();
	o->egrp = newegrp();
	kstrdup(&o->user, "inferno");
	strcpy(p->text, "init");
	p->fpstate = FPINIT;
	kprocchild(p, initproc, nil);
	ready(p);
}
