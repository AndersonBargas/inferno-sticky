#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"../port/error.h"
#include	<interp.h>

Ref	pidalloc;

struct
{
	Lock;
	Proc*	arena;
	Proc*	free;
}procalloc;

typedef struct
{
	Lock;
	Proc*	head;
	Proc*	tail;
}Schedq;

static Schedq	runq[Nrq];
static ulong	occupied;
int	nrdy;

static void	procreset(Proc*);

char *statename[] =
{			/* BUG: generate automatically */
	"Dead",
	"Moribund",
	"Ready",
	"Scheding",
	"Running",
	"Queueing",
	"Wakeme",
	"Broken",
	"Stopped",
	"Rendez",
};

/*
 * Kernel stacks are filled with STKFILL.  The lowest STKGUARD words must
 * keep it: stackcheck() looks at them at every switch out (sched) and at
 * every clock tick, and panics with the name of the process instead of
 * letting an overflow be found later as somebody else's broken memory.  The
 * first word that lost the pattern is how deep the stack ever went
 * (stackused, the last column of /dev/kprocs).  No lock and no allocation,
 * so it can run at interrupt level.
 */
enum
{
	STKFILL		= 0x57AC57AC,
	STKGUARD	= 4,			/* words */
	STKWORDS	= KSTACK/sizeof(ulong),
	Keepstk		= 8,			/* dead slots that keep a heap stack */
};

void
stackfill(ulong *w, int n)
{
	while(--n >= 0)
		*w++ = STKFILL;
}

/* bytes, of the n words of the stack at w, that were ever used */
int
stackused(ulong *w, int n)
{
	int i;

	for(i = 0; i < n && w[i] == STKFILL; i++)
		;
	return (n-i)*sizeof(ulong);
}

int
stackbroken(ulong *w)
{
	int i;

	for(i = 0; i < STKGUARD; i++)
		if(w[i] != STKFILL)
			return 1;
	return 0;
}

/*
 * The boot stack: main() runs on it, and then the scheduler, for ever.
 * It gets the same pattern and guard.  Called by main() as soon as it can:
 * what is below its own frame is filled, less the room for this function's.
 */
static ulong	*bootstk;
static int	bootstkn;	/* words */

void
bootstackinit(ulong *base, ulong *top)
{
	ulong *volatile w;
	ulong here;

	for(w = base; w < &here - 64; w++)
		*w = STKFILL;
	bootstkn = top - base;
	bootstk = base;
}

/* bytes of the boot stack ever used; *size is what it has */
int
bootstackused(int *size)
{
	*size = bootstkn*sizeof(ulong);
	return stackused(bootstk, bootstkn);
}

int
bootstackbroken(void)
{
	return bootstk != nil && stackbroken(bootstk);
}

void
stackcheck(Proc *p)
{
	if(bootstackbroken()){
		stackfill(bootstk, STKGUARD);
		panic("boot stack overflow (stack %p, %d bytes)",
			bootstk, bootstkn*sizeof(ulong));
	}
	if(p == nil || p->kstack == nil || !stackbroken((ulong*)p->kstack))
		return;
	stackfill((ulong*)p->kstack, STKGUARD);	/* panic comes through here */
	panic("kernel stack overflow: %lud %s (stack %p, %d bytes)",
		p->pid, p->text, p->kstack, KSTACK);
}

/*
 * Always splhi()'ed.
 */
void
schedinit(void)		/* never returns */
{
	setlabel(&m->sched);
	if(up) {
/*
		if((e = up->edf) && (e->flags & Admitted))
			edfrecord(up);
*/
		m->proc = nil;
		switch(up->state) {
		case Running:
			ready(up);
			break;
		case Moribund:
			up->state = Dead;
/*
			edfstop(up);
			if(up->edf){
				free(up->edf);
				up->edf = nil;
			}
*/
			/*
			 * Holding locks from pexit:
			 * 	procalloc
			 */
			if(disneedvm()){
				/*
				 * The table was full when a Dis process
				 * blocked, and nobody runs the others: the
				 * slot goes straight to an interpreter.
				 */
				unlock(&procalloc);	/* first: it restores pri */
				procreset(up);
				up->kp = 1;
				up->psstate = nil;
				up->nerrlab = 0;
				strcpy(up->text, "dis");
				kprocchild(up, vmachine, nil);
				up->mach = nil;
				ready(up);
				break;
			}
			up->qnext = procalloc.free;
			procalloc.free = up;
			unlock(&procalloc);
			break;
		}
		up->mach = nil;
		up = nil;
	}
	sched();
}

void
sched(void)
{
#ifdef WIFI
	/*
	 * WiFi Phase C (docs/port-plan.md §87.2): the blob runs WINDOWED but
	 * the kernel (call0) can call sched() from inside the blob chain (the
	 * print lock, an unlock with higher priority, the ppTask sleep).  The
	 * setlabel/gotolabel below does not save WINDOWBASE: switching
	 * processes with a rotated window would corrupt the registers.
	 * wifi_win_sched() saves the live windows, runs the real sched() at
	 * WINDOWBASE=0 on a private stack, and restores them.
	 */
	{
		extern int wifi_win_active(void);
		extern int wifi_win_sched(void);

		extern ulong wifi_sched_caller;

		wifi_sched_caller = (ulong)__builtin_return_address(0);
		/*
		 * A process switch requested from interrupt level while the
		 * interrupted process is inside the blob (unlock() calls
		 * sched() when a higher-priority process is ready, and the
		 * clock ISR unlocks the alarm list): skip it.  It is only a
		 * preemption (state Running); the process gives up the CPU at
		 * its next block.  Switching here took the windows from under
		 * the ISR frame and the process came back at WINDOWBASE 0.
		 */
		if(up != nil && wifi_win_active() && up->state == Running && !islo())
			return;
		if(up != nil && wifi_win_active() && wifi_win_sched() == 0)
			return;
	}
#endif
	if(up) {
		splhi();
		stackcheck(up);
		cpuout(up);	/* charge the slice it ran (clock.c) */
		procsave(up);
		if(setlabel(&up->sched)) {
			/* procrestore(up); */
			spllo();
			return;
		}
		gotolabel(&m->sched);
	}
	up = runproc();
#ifdef WIFI
	{
		/* each windowed process has its own window spill table
		 * (esp32s3/trap.S, wifi/osi_block.c) */
		extern void winspill_switch(Proc*);

		winspill_switch(up);
	}
#endif
	up->state = Running;
	cpuin(up);
	up->mach = MACHP(m->machno);	/* m might be a fixed address; use MACHP */
	m->proc = up;
	gotolabel(&up->sched);
}

void
ready(Proc *p)
{
	int s, pri;
	Schedq *rq;

	s = splhi();
/*
	if(edfready(p)){
		splx(s);
		return;
	}
*/
	/*
	 * Read before the lock, which raises up->pri: p is up when it gives
	 * the CPU away still running (schedinit).  The bit of PriLock was set
	 * then, for a queue with nobody in it, and stayed: anyhigher() was
	 * true for ever, and every tick took the CPU from whoever ran.
	 */
	pri = p->pri;
	rq = &runq[pri];
	lock(runq);
	p->rnext = 0;
	if(rq->tail)
		rq->tail->rnext = p;
	else
		rq->head = p;
	rq->tail = p;

	nrdy++;
	occupied |= 1<<pri;
	p->state = Ready;
	unlock(runq);
	splx(s);
}

int
anyready(void)
{
	/* same priority only */
	return occupied & (1<<up->pri);
}

int
anyhigher(void)
{
	return occupied & ((1<<up->pri)-1);
}

/*
 * Turns for the processes of one priority, in a kernel that does not
 * preempt among them (the ESP32-S3's without CLOCKPREEMPT): the VM calls
 * this between two slices, and gives the CPU to whoever waits for it once
 * it has had it for a whole tick.
 */
void
yieldtick(void)
{
	static ulong seen;	/* the clock is read once a tick */

	if(up == nil || up->state != Running || !islo() || MACHP(0)->ticks == seen)
		return;
	seen = MACHP(0)->ticks;
	if(anyready() && up->cpuin != 0 && perfnowus() - up->cpuin >= 1000000/HZ)
		sched();
}

int
preemption(int tick)
{
	if(up != nil && up->state == Running && !up->preempted &&
	   (anyhigher() || tick && anyready())){
		up->preempted = 1;
		sched();
		splhi();
		up->preempted = 0;
		return 1;
	}
	return 0;
}
		
Proc*
runproc(void)
{
	Proc *p, *l;
	Schedq *rq, *erq;

	erq = runq + Nrq - 1;
loop:
	splhi();
	for(rq = runq; rq->head == 0; rq++)
		if(rq >= erq) {
			idlehands();
			spllo();
			goto loop;
		}

	if(!canlock(runq))
		goto loop;
	/* choose first one we last ran on this processor at this level or hasn't moved recently */
	l = nil;
	for(p = rq->head; p != nil; p = p->rnext)
		if(p->mp == nil || p->mp == MACHP(m->machno) || p->movetime < MACHP(0)->ticks)
			break;
	if(p == nil)
		p = rq->head;
	/* p->mach==0 only when process state is saved */
	if(p == 0 || p->mach) {
		unlock(runq);
		goto loop;
	}
	if(p->rnext == nil)
		rq->tail = l;
	if(l)
		l->rnext = p->rnext;
	else
		rq->head = p->rnext;
	if(rq->head == nil){
		rq->tail = nil;
		occupied &= ~(1<<p->pri);
	}
	nrdy--;
	if(p->dbgstop){
		p->state = Stopped;
		unlock(runq);
		goto loop;
	}
	if(p->state != Ready)
		print("runproc %s %lud %s\n", p->text, p->pid, statename[p->state]);
	unlock(runq);
	p->state = Scheding;
	if(p->mp != MACHP(m->machno))
		p->movetime = MACHP(0)->ticks + HZ/10;
	p->mp = MACHP(m->machno);

/*
	if(edflock(p)){
		edfrun(p, rq == &runq[PriEdf]);	// start deadline timer and do admin
		edfunlock();
	}
*/
	return p;
}

int
setpri(int pri)
{
	int p;

	/* called by up so not on run queue */
	p = up->pri;
	up->pri = pri;
	if(up->state == Running && anyhigher())
		sched();
	return p;
}

/*
 * What a slot needs at the start of a new life.  No allocation: it also
 * runs in the scheduler (schedinit).
 */
static void
procreset(Proc *p)
{
	char *user;

	p->type = Unknown;
	p->state = Scheding;
	p->pri = PriNormal;
	p->psstate = "New";
	p->mach = 0;
	p->qnext = 0;
	p->fpstate = FPINIT;
	p->kp = 0;
	p->cpuus = 0;
	p->cpuin = 0;
	p->killed = 0;
	p->swipend = 0;
	p->mp = 0;
	p->movetime = 0;
	p->delaysched = 0;
	p->edf = nil;
	user = p->defenv.user;		/* the slot keeps the string */
	memset(&p->defenv, 0, sizeof(p->defenv));
	p->defenv.user = user;
	p->env = &p->defenv;
	p->dbgreg = 0;
	p->env->errstr = p->env->errbuf0;
	p->env->syserrstr = p->env->errbuf1;

	p->pid = incref(&pidalloc);
	if(p->pid == 0)
		panic("pidalloc");
}

static void
procfree(Proc *p)
{
	lock(&procalloc);
	p->state = Dead;
	p->qnext = procalloc.free;
	procalloc.free = p;
	unlock(&procalloc);
}

/*
 * A free slot, ready to be given a function.  If there is none, or no
 * memory for its stack, wait for it, or return nil when wait is 0.
 */
static Proc*
procnew(int wait)
{
	Proc *p;
	int fresh, n;

	lock(&procalloc);
	for(;;) {
		if(p = procalloc.free)
			break;

		unlock(&procalloc);
		if(!wait)
			return nil;
		resrcwait("no procs");
		lock(&procalloc);
	}
	procalloc.free = p->qnext;
	unlock(&procalloc);

	fresh = p->kstack == 0;
#ifdef KSTACKDRAM
	/* The stack is the hottest memory a proc touches (every call0 spill
	 * and every local).  Where the kernel has a fast bank 0 (ESP32-S3:
	 * internal DRAM vs PSRAM), take it from there while it lasts, leaving
	 * KSTACKDRAMRES free for later internal-only users.  Stacks are never
	 * freed (the Proc slot keeps it), so xalloc is fine here. */
	if(p->kstack == 0)
		p->kstack = xallocbank0(KSTACK, KSTACKDRAMRES);
#endif
	if(p->kstack == 0){
		p->kstack = wait ? smalloc(KSTACK) : malloc(KSTACK);
		if(p->kstack == 0){
			procfree(p);
			return nil;
		}
		p->kstkheap = 1;
		n = KSTACK;
	}else if(fresh)
		n = KSTACK;
	else
		n = stackused((ulong*)p->kstack, STKWORDS);
	/* a reused slot: only what its last owner touched */
	stackfill((ulong*)(p->kstack + KSTACK - n), n/sizeof(ulong));
	procreset(p);
	while(!addprog(p)){
		if(!wait){
			procfree(p);
			return nil;
		}
		resrcwait("no memory for a process");
	}
	kstrdup(&p->env->user, "*nouser");

	return p;
}

Proc*
newproc(void)
{
	return procnew(1);
}

/*
 * The stacks of dead slots go back to the heap, beyond the Keepstk that
 * the next processes will take: a burst of blocked processes must not
 * keep 8 KB each for ever.  Called by a process about to end, since no
 * process can free its own.
 */
static void
stacktrim(void)
{
	Proc *p;
	char *s;
	int n;

	do{
		s = nil;
		n = 0;
		lock(&procalloc);
		for(p = procalloc.free; p != nil; p = p->qnext)
			if(p->kstkheap && ++n > Keepstk){
				s = p->kstack;
				p->kstack = nil;
				p->kstkheap = 0;
				break;
			}
		unlock(&procalloc);
		free(s);
	}while(s != nil);
}

#ifdef FAULTTEST
/* stacks that came from the heap, in use or kept: how many there are varies */
int
heapstacks(void)
{
	int i, n;

	n = 0;
	for(i = 0; i < conf.nproc; i++)
		if(proctab(i)->kstkheap)
			n++;
	return n;
}
#endif

void
procinit(void)
{
	Proc *p;
	int i;

	procalloc.free = xalloc(conf.nproc*sizeof(Proc));
	procalloc.arena = procalloc.free;

	p = procalloc.free;
	for(i=0; i<conf.nproc-1; i++,p++)
		p->qnext = p+1;
	p->qnext = 0;

	debugkey('p', "processes", procdump, 0);
}

void
sleep(Rendez *r, int (*f)(void*), void *arg)
{
	int s;

	if(up == nil)
		panic("sleep() not in process (%lux)", getcallerpc(&r));
	/*
	 * spl is to allow lock to be called
	 * at interrupt time. lock is mutual exclusion
	 */
	s = splhi();

	lock(&up->rlock);
	lock(r);

	/*
	 * if killed or condition happened, never mind
	 */
	if(up->killed || f(arg)){
		unlock(r);
	}else{

		/*
		 * now we are committed to
		 * change state and call scheduler
		 */
		if(r->p != nil) {
			print("double sleep pc=0x%lux %lud %lud r=0x%lux\n", getcallerpc(&r), r->p->pid, up->pid, r);
			dumpstack();
			panic("sleep");
		}
		up->state = Wakeme;
		r->p = up;
		unlock(r);
		up->swipend = 0;
		up->r = r;	/* for swiproc */
		unlock(&up->rlock);

		sched();
		splhi();	/* sched does spllo */

		lock(&up->rlock);
		up->r = nil;
	}

	if(up->killed || up->swipend) {
		up->killed = 0;
		up->swipend = 0;
		unlock(&up->rlock);
		splx(s);
		error(Eintr);
	}
	unlock(&up->rlock);
	splx(s);
}

int
tfn(void *arg)
{
	return (long)(MACHP(0)->ticks - up->twhen) >= 0 || (*up->tfn)(arg);
}

void
tsleep(Rendez *r, int (*fn)(void*), void *arg, int ms)
{
	ulong when;
	Proc *f, **l;

	if(up == nil)
		panic("tsleep() not in process (0x%lux)", getcallerpc(&r));

	when = MS2TK(ms)+MACHP(0)->ticks;
	if(when == 0)
		when = 1;	/* 0 marks an entry that is over */
	lock(&talarm);
	/* take out of list if checkalarm didn't */
	if(up->trend) {
		l = &talarm.list;
		for(f = *l; f; f = f->tlink) {
			if(f == up) {
				*l = up->tlink;
				break;
			}
			l = &f->tlink;
		}
	}
	/*
	 * Insert in increasing time order.  The tick count wraps, so times
	 * are compared by their difference; an entry that is over (twhen 0)
	 * waits for checkalarms to drop it and has no place in the order.
	 */
	l = &talarm.list;
	for(f = *l; f; f = f->tlink) {
		if(f->twhen != 0 && (long)(f->twhen - when) >= 0)
			break;
		l = &f->tlink;
	}
	up->trend = r;
	up->twhen = when;
	up->tfn = fn;
	up->tlink = *l;
	*l = up;
	unlock(&talarm);

	if(waserror()){
		up->twhen = 0;
		nexterror();
	}
	sleep(r, tfn, arg);
	up->twhen = 0;
	poperror();
}

int
wakeup(Rendez *r)
{
	Proc *p;
	int s;

	s = splhi();
	lock(r);
	p = r->p;
	if(p){
		r->p = nil;
		if(p->state != Wakeme)
			panic("wakeup: state");
		ready(p);
	}
	unlock(r);
	splx(s);
	return p != nil;
}

void
swiproc(Proc *p, int interp)
{
	ulong s;
	Rendez *r;

	if(p == nil)
		return;

	s = splhi();
	lock(&p->rlock);
	if(!interp)
		p->killed = 1;
	r = p->r;
	if(r != nil) {
		lock(r);
		if(r->p == p){
			p->swipend = 1;
			r->p = nil;
			ready(p);
		}
		unlock(r);
	}
	unlock(&p->rlock);
	splx(s);
}

void
notkilled(void)
{
	lock(&up->rlock);
	up->killed = 0;
	unlock(&up->rlock);
}

void
pexit(char*, int)
{
	Osenv *o;

	up->alarm = 0;

	o = up->env;
	if(o != nil){
		closefgrp(o->fgrp);
		closepgrp(o->pgrp);
		closeegrp(o->egrp);
		closesigs(o->sigs);
	}

	stacktrim();

	/* Sched must not loop for this lock */
	lock(&procalloc);

/*
	edfstop(up);
*/
	up->state = Moribund;
	sched();
	panic("pexit");
}

Proc*
proctab(int i)
{
	return &procalloc.arena[i];
}

/*
 * Quantos procs estao vivos (a tabela tem conf.nproc).  O beat mostra
 * esse numero: cada `spawn' de Limbo e cada maquina do Dis ocupam um
 * slot, e quando a tabela enche o `newproc' dorme em "no procs" -- no
 * silicio isso congela o prog que tentou criar o filho.
 */
int
nprocs(void)
{
	int i, n;

	n = 0;
	for(i=0; i<conf.nproc; i++)
		if(procalloc.arena[i].state != Dead)
			n++;
	return n;
}

/*
 * One line per live process for /dev/kprocs: pid, name, state and the
 * CPU time it has run, in ms, measured at every switch (cpuin/cpuout,
 * clock.c).  The process reading gets its running slice too.  The last
 * column is the most stack it ever used, in bytes, of KSTACK.
 */
char*
procstat(char *s, char *e)
{
	Proc *p;
	uvlong us, now;
	int i;

	now = perfnowus();
	for(i=0; i<conf.nproc; i++) {
		p = &procalloc.arena[i];
		if(p->state == Dead)
			continue;
		us = p->cpuus;
		if(p->cpuin != 0 && now > p->cpuin)
			us += now - p->cpuin;
		s = seprint(s, e, "%5lud %-14s %-8s %8lud %5d\n", p->pid, p->text,
			statename[p->state], (ulong)(us/1000),
			p->kstack != nil ? stackused((ulong*)p->kstack, STKWORDS) : 0);
	}
	return s;
}

void
procdump(void)
{
	int i;
	char *s;
	Proc *p;
	char tmp[14];

	for(i=0; i<conf.nproc; i++) {
		p = &procalloc.arena[i];
		if(p->state == Dead)
			continue;

		s = p->psstate;
		if(s == nil)
			s = "kproc";
		if(p->state == Wakeme)
			snprint(tmp, sizeof(tmp), " /%.8lux", p->r);
		else
			*tmp = '\0';
		print("%lux:%3lud:%14s pc %.8lux %s/%s qpc %.8lux pri %d%s\n",
			p, p->pid, p->text, p->pc, s, statename[p->state], p->qpc, p->pri, tmp);
	}
}

static int
kprocnew(char *name, void (*func)(void *), void *arg, int flags, int wait)
{
	Proc *p;
	Pgrp *pg;
	Fgrp *fg;
	Egrp *eg;

	p = procnew(wait);
	if(p == nil)
		return 0;
	p->psstate = 0;
	p->kp = 1;

	p->fpsave = up->fpsave;
	p->scallnr = up->scallnr;
	p->nerrlab = 0;

	kstrdup(&p->env->user, up->env->user);
	if(flags & KPDUPPG) {
		pg = up->env->pgrp;
		incref(pg);
		p->env->pgrp = pg;
	}
	if(flags & KPDUPFDG) {
		fg = up->env->fgrp;
		incref(fg);
		p->env->fgrp = fg;
	}
	if(flags & KPDUPENVG) {
		eg = up->env->egrp;
		if(eg != nil)
			incref(eg);
		p->env->egrp = eg;
	}

	kprocchild(p, func, arg);

	strcpy(p->text, name);

	ready(p);
	return 1;
}

void
kproc(char *name, void (*func)(void *), void *arg, int flags)
{
	kprocnew(name, func, arg, flags, 1);
}

/* kproc, but 0 instead of waiting when there is no slot or no memory */
int
kproctry(char *name, void (*func)(void *), void *arg, int flags)
{
	return kprocnew(name, func, arg, flags, 0);
}

void
errorf(char *fmt, ...)
{
	va_list arg;
	char buf[PRINTSIZE];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof(buf), fmt, arg);
	va_end(arg);
	error(buf);
}

void
error(char *err)
{
	if(up == nil)
		panic("error(%s) not in a process", err);
	spllo();
	if(up->nerrlab > NERR)
		panic("error stack too deep");
	if(err != up->env->errstr)
		kstrcpy(up->env->errstr, err, ERRMAX);
	setlabel(&up->errlab[NERR-1]);
	nexterror();
}

#include "errstr.h"

/* Set kernel error string */
void
kerrstr(char *err, uint size)
{

	char tmp[ERRMAX];

	kstrcpy(tmp, up->env->errstr, sizeof(tmp));
	kstrcpy(up->env->errstr, err, ERRMAX);
	kstrcpy(err, tmp, size);
}

/* Get kernel error string */
void
kgerrstr(char *err, uint size)
{
	char tmp[ERRMAX];

	kstrcpy(tmp, up->env->errstr, sizeof(tmp));
	kstrcpy(up->env->errstr, err, ERRMAX);
	kstrcpy(err, tmp, size);
}

/* Set kernel error string, using formatted print */
void
kwerrstr(char *fmt, ...)
{
	va_list arg;
	char buf[ERRMAX];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof(buf), fmt, arg);
	va_end(arg);
	kstrcpy(up->env->errstr, buf, ERRMAX);
}

void
werrstr(char *fmt, ...)
{
	va_list arg;
	char buf[ERRMAX];

	va_start(arg, fmt);
	vseprint(buf, buf+sizeof(buf), fmt, arg);
	va_end(arg);
	kstrcpy(up->env->errstr, buf, ERRMAX);
}

/*
 * With no waserror() pending there is nowhere to go: errlab[-1] is some
 * other field of the Proc, and jumping through it is a crash far from the
 * cause.  A kernel process that let an error escape ends, and says so; the
 * interpreter cannot go on without its process.
 */
void
nexterror(void)
{
	if(up->nerrlab <= 0){
		up->nerrlab = 0;
		if(!up->kp || up->type == Interp)
			panic("%s: error outside waserror: %s", up->text, up->env->errstr);
		print("kproc %s: error outside waserror: %s; process ended\n",
			up->text, up->env->errstr);
		pexit("", 0);
	}
	gotolabel(&up->errlab[--up->nerrlab]);
}

/* for dynamic modules - functions not macros */
	
void*
waserr(void)
{
	up->nerrlab++;
	return &up->errlab[up->nerrlab-1];
}

void
poperr(void)
{
	up->nerrlab--;
}

char*
enverror(void)
{
	return up->env->errstr;
}

void
exhausted(char *resource)
{
	char buf[64];

	snprint(buf, sizeof(buf), "no free %s", resource);
	iprint("%s\n", buf);
	error(buf);
}

/*
 *  change ownership to 'new' of all processes owned by 'old'.  Used when
 *  eve changes.
 */
void
renameuser(char *old, char *new)
{
	Proc *p, *ep;
	Osenv *o;

	ep = procalloc.arena+conf.nproc;
	for(p = procalloc.arena; p < ep; p++) {
		o = &p->defenv;
		if(o->user != nil && strcmp(o->user, old) == 0)
			kstrdup(&o->user, new);
	}
}

int
return0(void*)
{
	return 0;
}

void
setid(char *name, int owner)
{
	if(!owner || iseve())
		kstrdup(&up->env->user, name);
}

void
rptwakeup(void *o, void *ar)
{
	Rept *r;

	r = ar;
	if(r == nil)
		return;
	lock(&r->l);
	r->o = o;
	unlock(&r->l);
	wakeup(&r->r);
}

static int
rptactive(void *a)
{
	Rept *r = a;
	int i;
	lock(&r->l);
	i = r->active(r->o);
	unlock(&r->l);
	return i;
}

static void
rproc(void *a)
{
	long now, then;
	ulong t;
	int i;
	void *o;
	Rept *r;

	r = a;
	t = r->t;

Wait:
	sleep(&r->r, rptactive, r);
	lock(&r->l);
	o = r->o;
	unlock(&r->l);
	then = TK2MS(MACHP(0)->ticks);
	for(;;){
		tsleep(&up->sleep, return0, nil, t);
		now = TK2MS(MACHP(0)->ticks);
		if(waserror())
			break;
		i = r->ck(o, now-then);
		poperror();
		if(i == -1)
			goto Wait;
		if(i == 0)
			continue;
		then = now;
		acquire();
		if(waserror()) {
			release();
			break;
		}
		r->f(o);
		poperror();
		release();
	}
	pexit("", 0);
}

void*
rptproc(char *s, int t, void *o, int (*active)(void*), int (*ck)(void*, int), void (*f)(void*))
{
	Rept *r;

	r = mallocz(sizeof(Rept), 1);
	if(r == nil)
		return nil;
	r->t = t;
	r->active = active;
	r->ck = ck;
	r->f = f;
	r->o = o;
	kproc(s, rproc, r, KPDUP);
	return r;
}

#ifdef WIFI
/*
 * ISR-safe snapshot of the scheduler for the WiFi profile dump: every
 * live process (pid, name, state, priority, saved pc, wait point) and
 * each non-empty run queue.  No locks: it is a diagnostic.
 */
void
procdumpisr(void (*puts)(char*))
{
	char b[160];
	Proc *p, *q;
	int i, n;

	snprint(b, sizeof b, "[sched] up %p nrdy %d occupied %#lux\n", up, nrdy, occupied);
	puts(b);
	p = procalloc.arena;
	for(i = 0; p != nil && i < conf.nproc; i++, p++){
		if(p->state == Dead)
			continue;
		snprint(b, sizeof b, "[sched]  pid %lud %s %s pri %d pc %#lux r %p tw %lud\n",
			p->pid, p->text != nil ? p->text : "?",
			p->state < nelem(statename) ? statename[p->state] : "?",
			p->pri, p->pc, p->r, p->twhen);
		puts(b);
	}
	for(i = 0; i < Nrq; i++){
		if(runq[i].head == nil)
			continue;
		n = snprint(b, sizeof b, "[sched]  runq %d:", i);
		for(q = runq[i].head; q != nil && n < (int)sizeof b - 24; q = q->rnext)
			n += snprint(b+n, sizeof b - n, " %lud", q->pid);
		snprint(b+n, sizeof b - n, "\n");
		puts(b);
	}
}
#endif
