#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include <isa.h>
#include <interp.h>
#include <kernel.h>
#include "raise.h"

enum {
	Maxidlevm	= 8,	/* idle interpreters kept; the others end */
};

struct
{
	Lock	l;
	Prog*	runhd;
	Prog*	runtl;
	Prog*	head;
	Prog*	tail;
	Rendez	irend;
	int	idle;
	int	nyield;
	int	creating;
	Proc*	vmq;		/* queue of procs wanting vm */
	Proc*	vmqt;
	Proc*	idlevmq;	/* queue of procs wanting work */
	int	nidlevm;	/* how many */
	Atidle*	idletasks;
} isched;

/*
 * The right to run the VM, as a lock: never taken, it only says who runs
 * the VM and gives those that wait for it something to wait for, so that
 * lockstat.c can follow a wait through the VM.
 */
QLock	disvm;

static void
vmowner(Proc *p, ulong pc)
{
	disvm.qowner = p != nil ? p->pid : 0;
	disvm.qownerpc = pc;
}

int	bflag;
int	cflag;

/*
 * Diagnostico de performance (make image DISPROF=1): taxa de instrucoes
 * de Dis por segundo e mistura de opcodes.  Os contadores vivem em
 * libinterp/xec.c (xec()); aqui so' se imprime.  Ver
 * docs/dis-performance.md.
 */
#ifdef DISPROF
#ifndef DISPROFMS
#define DISPROFMS	20000		/* dump do histograma (ms de uptime) */
#endif
extern	ulong	dispro_total;
extern	void	disprodump(void);
static	ulong	disprolast;	/* ticks da ultima amostra */
static	ulong	disprolastn;	/* total na ultima amostra */
static	int	disprodone;
#endif

uvlong	gcbusy;
uvlong	gcidle;
uvlong	gcidlepass;
uvlong	gcpartial;
int keepbroken = 1;
static Prog*	proghash[64];

/*
 * Baseline instrumentation (beat.c): microseconds this kproc spent blocked
 * in the idle sleep, i.e. with no runnable Dis prog.  The wall clock is the
 * SoC SYSTIMER through perfnowus(); when it does not count the two reads
 * return 0 and nothing is added, so the behaviour does not change.
 */
uvlong	disidleus;
ulong	dissteps;	/* steps of the VM done: the progress health.c watches */

static void
idlesleep(void)
{
	uvlong t0, t1;

	t0 = perfnowus();
	sleep(&isched.irend, tready, 0);
	t1 = perfnowus();
	/*
	 * perfnowus() is monotonic (perf.c extends the 2^28 us wrap), so the
	 * difference is the real time asleep.  Skip when the clock was not
	 * counting (0) at one of the two ends -- the boot case, before the
	 * epd turns the SYSTIMER on.
	 */
	if(t0 != 0 && t1 != 0)
		disidleus += t1 - t0;
}

static Progs*	delgrp(Prog*);
static void	addgrp(Prog*, Prog*);
void	printgrp(Prog*, char*);

static Prog**
pidlook(int pid)
{
	ulong h;
	Prog **l;

	h = (ulong)pid % nelem(proghash);
	for(l = &proghash[h]; *l != nil && (*l)->pid != pid; l = &(*l)->pidlink)
		;
	return l;
}

int
tready(void *a)
{
	USED(a);
	return isched.runhd != nil || isched.vmq != nil;
}

/* is there a Dis process the VM should be running? (from the clock tick) */
int
disready(void)
{
	return isched.runhd != nil || isched.vmq != nil;
}

Prog*
progpid(int pid)
{
	return *pidlook(pid);
}

Prog*
progn(int n)
{
	Prog *p;

	for(p = isched.head; p && n--; p = p->next)
		;
	return p;
}

int
nprog(void)
{
	int n;
	Prog *p;

	n = 0;
	for(p = isched.head; p; p = p->next)
		n++;
	return n;
}

static void
accountant(void)
{
	Prog *p;

	p = isched.runhd;
	if(p != nil)
		p->ticks++;
}

enum {
	Busygcgap	= 40,	/* ms: about what 256 slices of a program that computes take */
};
static ulong	busygctick;	/* tick of the last pass of the collector, or of the last sleep */
static int	gccounter;	/* passos da VM entre fatias de GC (ver vmachine) */

/*
 * G3 (docs/gc-options.md): the idle collector used to run up to three
 * epochs every time the VM had nothing to run, even with an unchanged
 * heap -- measured on Mesa at ~113 sweeps for 166k Dis instructions,
 * almost all from here (PSRAM traffic and battery on silicon).
 *
 * The gate has two parts: the heap must have changed since the last idle
 * round (pool nalloc+nfree) and at least Idlegcgap must have passed.  The
 * gap is the InferNode rule; an idle device must not collect forever.
 * Nothing changes for the CPU path (gccounter in vmachine) or for the
 * explicit collector in devbench.  `IDLEGC=0' restores the old policy.
 */
#ifdef IDLEGC
enum {
	Idlegcgap	= 60000,	/* ms between two idle GC rounds */
};
static uvlong	idleseen;	/* heap activity at the last idle round */
static ulong	idlegclast;	/* m->ticks of the last idle round */
static int	idlegcdone;	/* 1 after the first idle round (boot) */

static uvlong
idleheap(void)
{
	return poolactivity(heapmem);
}

static int
idlegcdue(void)
{
	if(!gcruns())
		return 0;
	if(idleheap() == idleseen)
		return 0;
	/* the first round after boot is not held back by the gap */
	if(!idlegcdone)
		return 1;
	return (long)(MACHP(0)->ticks - idlegclast) >= MS2TK(Idlegcgap);
}
#endif

/*
 * A slice of the collector with programs to run.
 */
static void
execatbusy(void)
{
	up->type = BusyGC;
	pushrun(up->prog);
	rungc(isched.head);
	up->type = Interp;
	delrunq(up->prog);
	busygctick = MACHP(0)->ticks;
}

static void
execatidle(void)
{
	int done;

	if(tready(nil))
		return;

	gcidle++;
	up->type = IdleGC;
	up->iprog = nil;
	addrun(up->prog);

	done = gccolor+3;
	while(gccolor < done && gcruns()) {
		if(isched.vmq != nil || isched.runhd != isched.runtl) {
			gcpartial++;
			break;
		}
		rungc(isched.head);
		gcidlepass++;
		if(((ulong)gcidlepass&0xFF) == 0 || anyready())
			sched();
	}
#ifdef IDLEGC
	idleseen = idleheap();
	idlegclast = MACHP(0)->ticks;
	idlegcdone = 1;
#endif

	up->type = Interp;
	delrunq(up->prog);
}

Prog*
newprog(Prog *p, Modlink *m)
{
	Heap *h;
	Prog *n, **ph;
	Osenv *on, *op;
	static int pidnum;

	if(p != nil){
		if(p->group != nil)
			p->flags |= p->group->flags & Pkilled;
		if(p->kill != nil)
			error(p->kill);
		if(p->flags & Pkilled)
			error("");
	}
	n = malloc(sizeof(Prog)+sizeof(Osenv));
	if(n == 0){
		if(p == nil)
			panic("no memory");
		else
			error(exNomem);
	}

	n->pid = ++pidnum;
	if(n->pid <= 0)
		panic("no pids");
	n->group = nil;

	if(isched.tail != nil) {
		n->prev = isched.tail;
		isched.tail->next = n;
	}
	else {
		isched.head = n;
		n->prev = nil;
	}
	isched.tail = n;

	ph = pidlook(n->pid);
	if(*ph != nil)
		panic("dup pid");
	n->pidlink = nil;
	*ph = n;

	n->osenv = (Osenv*)((uchar*)n + sizeof(Prog));
	n->xec = xec;
	n->quanta = PQUANTA;
	n->flags = 0;
	n->exval = H;

	h = D2H(m);
	h->ref++;
	Setmark(h);
	n->R.M = m;
	n->R.MP = m->MP;
	if(m->MP != H)
		Setmark(D2H(m->MP));
	addrun(n);

	if(p == nil){
		newgrp(n);
		return n;
	}

	addgrp(n, p);
	n->flags = p->flags;
	if(p->flags & Prestrict)
		n->flags |= Prestricted;
	memmove(n->osenv, p->osenv, sizeof(Osenv));
	op = p->osenv;
	on = n->osenv;
	on->waitq = op->childq;
	on->childq = nil;
	on->debug = nil;
	incref(on->pgrp);
	incref(on->fgrp);
	if(on->egrp != nil)
		incref(on->egrp);
	if(on->sigs != nil)
		incref(on->sigs);
	on->user = nil;
	kstrdup(&on->user, op->user);
	on->errstr = on->errbuf0;
	on->syserrstr = on->errbuf1;

	return n;
}

void
delprog(Prog *p, char *msg)
{
	Osenv *o;
	Prog **ph;

	tellsomeone(p, msg);	/* call before being removed from prog list */

	/*
	 * out of the pid table before the groups go: closing can let other
	 * programs run, and a reader of /prog/n/fd found p and walked the
	 * freed table of descriptors
	 */
	ph = pidlook(p->pid);
	if(*ph == nil)
		panic("lost pid");
	*ph = p->pidlink;
	p->pidlink = nil;

	o = p->osenv;
	release();
	closepgrp(o->pgrp);
	closefgrp(o->fgrp);
	closeegrp(o->egrp);
	closesigs(o->sigs);
	acquire();

	delgrp(p);

	if(p->prev)
		p->prev->next = p->next;
	else
		isched.head = p->next;

	if(p->next)
		p->next->prev = p->prev;
	else
		isched.tail = p->prev;

	if(p == isched.runhd) {
		isched.runhd = p->link;
		if(p->link == nil)
			isched.runtl = nil;
	}
	p->state = 0xdeadbeef;
	free(o->user);
	free(p->killstr);
	free(p->exstr);
	free(p);
}

void
renameproguser(char *old, char *new)
{
	Prog *p;
	Osenv *o;

	acquire();
	for(p = isched.head; p; p = p->next){
		o = p->osenv;
		if(o->user != nil && strcmp(o->user, old) == 0)
			kstrdup(&o->user, new);
	}
	release();
}

void
tellsomeone(Prog *p, char *buf)
{
	Osenv *o;

	if(waserror())
		return;
	o = p->osenv;
	if(o->childq != nil)
		qproduce(o->childq, buf, strlen(buf));
	if(o->waitq != nil)
		qproduce(o->waitq, buf, strlen(buf));
	poperror();
}

static void
swiprog(Prog *p)
{
	Proc *q, *eq;

	q = proctab(0);
	for(eq = q+conf.nproc; q < eq; q++) {
		if(q->iprog == p) {
			swiproc(q, 1);
			return;
		}
	}
	/*print("didn't find\n");*/
}

static Prog*
grpleader(Prog *p)
{
	Progs *g;
	Prog *l;

	g = p->group;
	if(g != nil && (l = g->head) != nil && l->pid == g->id)
		return l;
	return nil;
}

int
exprog(Prog *p, char *exc)
{
	switch(p->state) {
	case Palt:
		altdone(p->R.s, p, nil, -1);
		break;
	case Psend:
		cqdelp(&p->chan->send, p);
		break;
	case Precv:
		cqdelp(&p->chan->recv, p);
		break;
	case Pready:
		break;
	case Prelease:
		swiprog(p);
		break;
	case Pexiting:
	case Pbroken:
	case Pdebug:
		return 0;
	default:
		panic("exprog - bad state 0x%x\n", p->state);
	}
	if(p->state != Pready && p->state != Prelease)
		addrun(p);
	if(p->kill == nil){
		if(p->killstr == nil){
			p->killstr = malloc(ERRMAX);
			if(p->killstr == nil){
				p->kill = Enomem;
				return 1;
			}
		}
		kstrcpy(p->killstr, exc, ERRMAX);
		p->kill = p->killstr;
	}
	return 1;
}

static void
propex(Prog *p, char *estr)
{
	Prog *f, *nf, *pgl;

	if(!(p->flags & (Ppropagate|Pnotifyleader)) || p->group == nil)
		return;
	if(*estr == 0){
		if((p->flags & Pkilled) == 0)
			return;
		estr = "killed";
	}
	pgl = grpleader(p);
	if(pgl == nil)
		pgl = p;
	if(!(pgl->flags & (Ppropagate|Pnotifyleader)))
		return;	/* exceptions are local; don't propagate */
	for(f = p->group->head; f != nil; f = nf){
		nf = f->grpnext;
		if(f != p && f != pgl){
			if(pgl->flags & Ppropagate)
				exprog(f, estr);
			else{
				f->flags &= ~(Ppropagate|Pnotifyleader);	/* prevent recursion */
				killprog(f, "killed");
			}
		}
	}
	if(p != pgl)
		exprog(pgl, estr);
}

int
killprog(Prog *p, char *cause)
{
	Osenv *env;
	Prog *q;

	USED(cause);
	if(p == isched.runhd) {
		p->kill = "";
		p->flags |= Pkilled;
		p->state = Pexiting;
		return 0;
	}

	switch(p->state) {
	case Palt:
		altdone(p->R.s, p, nil, -1);
		break;
	case Psend:
		cqdelp(&p->chan->send, p);
		break;
	case Precv:
		cqdelp(&p->chan->recv, p);
		break;
	case Pready:
		delrunq(p);
		break;
	case Prelease:
		p->kill = "";
		p->flags |= Pkilled;
		p->state = Pexiting;
		swiprog(p);
		/* No break */
	case Pexiting:
		return 0;
	case Pbroken:
	case Pdebug:
		break;
	default:
		panic("killprog - bad state 0x%x\n", p->state);
	}

	if(p->addrun != nil) {
		p->kill = "";
		p->flags |= Pkilled;
		p->addrun(p);
		p->addrun = nil;
		return 0;
	}

	env = p->osenv;
	if(env->debug != nil) {
		p->state = Pbroken;
		dbgexit(p, 0, cause);
		return 0;
	}

	/*
	 * It ends by itself (xec, progexit), as one that runs or is in a
	 * system call does.  What it has open is closed on the way out, and
	 * the close of a remote file waits for a server that may not answer:
	 * the killer, often the shell, must not be the one to wait.  It goes
	 * first in the queue, to be gone by the time the killer goes on
	 * unless something does make it wait.
	 */
	p->kill = "";
	p->flags |= Pkilled;
	p->state = Pready;
	if((q = isched.runhd) == nil){
		p->link = nil;
		isched.runhd = p;
	}else{
		p->link = q->link;
		q->link = p;
	}
	if(p->link == nil)
		isched.runtl = p;

	return 1;
}

void
newgrp(Prog *p)
{
	Progs *pg, *g;

	if(p->group != nil && p->group->id == p->pid)
		return;
	g = malloc(sizeof(*g));
	if(g == nil)
		error(Enomem);
	p->flags &= ~(Ppropagate|Pnotifyleader);
	g->id = p->pid;
	g->flags = 0;
	g->child = nil;
	pg = delgrp(p);
	g->head = g->tail = p;
	p->group = g;
	if(pg != nil){
		g->sib = pg->child;
		pg->child = g;
	}
	g->parent = pg;
}

static void
addgrp(Prog *n, Prog *p)
{
	Progs *g;

	n->group = p->group;
	if((g = n->group) != nil){
		n->grpnext = nil;
		if(g->head != nil){
			n->grpprev = g->tail;
			g->tail->grpnext = n;
		}else{
			n->grpprev = nil;
			g->head = n;
		}
		g->tail = n;
	}
}

static Progs*	freegrp(Progs*);

static Progs*
delgrp(Prog *p)
{
	Progs *g;

	g = p->group;
	if(g == nil)
		return nil;
	if(p->grpprev)
		p->grpprev->grpnext = p->grpnext;
	else
		g->head = p->grpnext;
	if(p->grpnext)
		p->grpnext->grpprev = p->grpprev;
	else
		g->tail = p->grpprev;
	p->grpprev = p->grpnext = nil;
	p->group = nil;

	/* killgrp still uses g while it kills the group: it frees g itself */
	if(g->head == nil && (g->flags & Pkilled) == 0)
		g = freegrp(g);
	return g;
}

/*
 * Free g, which has no Progs left, and each ancestor that is left
 * empty by it; subgroups move to the nearest surviving parent.
 * Returns that parent.
 */
static Progs*
freegrp(Progs *g)
{
	Progs *pg, *cg, **l;

	{
		/* move up, giving subgroups of groups with no Progs to their parents */
		do{
			if((pg = g->parent) != nil){
				pg = g->parent;
				for(l = &pg->child; *l != nil && *l != g; l = &(*l)->sib)
					;
				*l = g->sib;
			}
			/* put subgroups in new parent group */
			while((cg = g->child) != nil){
				g->child = cg->sib;
				cg->parent = pg;
				if(pg != nil){
					cg->sib = pg->child;
					pg->child = cg;
				}
			}
			free(g);
		}while((g = pg) != nil && g->head == nil && (g->flags & Pkilled) == 0);
	}
	return g;
}

void
printgrp(Prog *p, char *v)
{
	Progs *g;
	Prog *q;

	g = p->group;
	print("%s pid %d grp %d pgrp %d: [pid", v, p->pid, g->id, g->parent!=nil?g->parent->id:0);
	for(q = g->head; q != nil; q = q->grpnext)
		print(" %d", q->pid);
	print(" subgrp");
	for(g = g->child; g != nil; g = g->sib)
		print(" %d", g->id);
	print("]\n");
}

int
killgrp(Prog *p, char *msg)
{
	int i, npid, *pids;
	Prog *f;
	Progs *g;

	/* interpreter has been acquired */
	g = p->group;
	if(g == nil || g->head == nil)
		return 0;
	while(g->flags & Pkilled){
		/* another killgrp is at work on g, which can go meanwhile */
		npid = p->pid;
		release();
		acquire();
		if((p = progpid(npid)) == nil || (g = p->group) == nil || g->head == nil)
			return 0;
	}
	npid = 0;
	for(f = g->head; f != nil; f = f->grpnext)
		if(f->group != g)
			panic("killgrp");
		else
			npid++;
	/* use pids not Prog* because state can change during killprog (eg, in delprog) */
	pids = malloc(npid*sizeof(int));
	if(pids == nil)
		error(Enomem);
	npid = 0;
	for(f = g->head; f != nil; f = f->grpnext)
		pids[npid++] = f->pid;
	/*
	 * While Pkilled is set, delgrp leaves g allocated even when its
	 * last Prog goes (the caller need not be in the group): it is freed
	 * here, after the loop, instead of under our feet.
	 */
	g->flags |= Pkilled;
	if(waserror()) {
		g->flags &= ~Pkilled;
		if(g->head == nil)
			freegrp(g);
		free(pids);
		nexterror();
	}
	for(i = 0; i < npid; i++) {
		f = progpid(pids[i]);
		if(f != nil && f != currun())
			killprog(f, msg);
	}
	poperror();
	g->flags &= ~Pkilled;
	if(g->head == nil)
		freegrp(g);
	free(pids);
	return 1;
}

char	changup[] = "channel hangup";

void
killcomm(Progq **q)
{
	Prog *p;
	Progq *f;

	for (f = *q; f != nil; f = *q) {
		*q = f->next;
		p = f->prog;
		free(f);
		if(p == nil)
			return;
		p->ptr = nil;
		switch(p->state) {
		case Prelease:
			swiprog(p);
			break;
		case Psend:
		case Precv:
			p->kill = changup;
			addrun(p);
			break;
		case Palt:
			altgone(p);
			break;
		}
	}
}

int
addprog(Proc *p)
{
	Prog *n;

	if((n = p->prog) == nil) {
		n = malloc(sizeof(Prog));
		if(n == nil)
			return 0;
		p->prog = n;
	}
	memset(n, 0, sizeof(Prog));
	n->osenv = p->env;
	return 1;
}

static void
cwakeme(Prog *p)
{
	Osenv *o;

	p->addrun = nil;
	o = p->osenv;
	wakeup(o->rend);
}

static int
cdone(void *vp)
{
	Prog *p = vp;

	return p->addrun == nil || p->kill != nil;
}

void
cblock(Prog *p)
{
	Osenv *o;

	p->addrun = cwakeme;
	o = p->osenv;
	o->rend = &up->sleep;
	release();

	/*
	 * To allow cdone(p) safely after release,
	 * p must be currun before the release.
	 * Exits in the error case with the vm acquired.
	 */
	if(waserror()) {
		acquire();
		p->addrun = nil;
		nexterror();
	}
	sleep(o->rend, cdone, p);
	if (p->kill != nil)
		error(Eintr);
	poperror();
	acquire();
}

void
addrun(Prog *p)
{
	if(p->addrun != 0) {
		p->addrun(p);
		return;
	}
	if(p->state == Pready && p != (Prog *)up->prog)
		panic("addrun of ready prog %8.8p by %8.8lux\n", p, getcallerpc(&p));
	p->state = Pready;
	p->link = nil;
	if(isched.runhd == nil)
		isched.runhd = p;
	else
		isched.runtl->link = p;

	isched.runtl = p;
}

Prog*
delrun(int state)
{
	Prog *p;

	p = isched.runhd;
	p->state = state;
	isched.runhd = p->link;
	if(p->link == nil)
		isched.runtl = nil;

	return p;
}

void
delrunq(Prog *p)
{
	Prog *prev, *f;

	prev = nil;
	for(f = isched.runhd; f; f = f->link) {
		if(f == p)
			break;
		prev = f;
	}
	if(f == nil)
		return;
	if(prev == nil)
		isched.runhd = p->link;
	else
		prev->link = p->link;
	if(p == isched.runtl)
		isched.runtl = prev;
}

Prog*
delruntail(int state)
{
	Prog *p;

	p = isched.runtl;
	delrunq(isched.runtl);
	p->state = state;
	return p;
}

Prog*
currun(void)
{
	return isched.runhd;
}

Prog*
schedmod(Module *m)
{
	Heap *h;
	Type *t;
	Prog *p;
	Modlink *ml;
	Frame f, *fp;

	ml = mklinkmod(m, 0);

	if(m->origmp != H && m->ntype > 0) {
		t = m->type[0];
		h = nheap(t->size);
		h->t = t;
		t->ref++;
		ml->MP = H2D(uchar*, h);
		newmp(ml->MP, m->origmp, t);
	}

	p = newprog(nil, ml);
	h = D2H(ml);
	h->ref--;
	print("schedmod: %s entry=%lux prog=%p\n", m->name, m->entry, p);
	p->R.PC = m->entry;
	fp = &f;
	R.s = &fp;
	f.t = m->entryt;
	newstack(p);
	initmem(m->entryt, p->R.FP);

	return p;
}

void
acquire(void)
{
	int empty;
	Prog *p;

	lock(&isched.l);
	if(isched.idle) {
		isched.idle = 0;
		vmowner(up, getcallerpc(&empty));
		unlock(&isched.l);
	}
	else {
		up->qnext = nil;
		if(isched.vmq != nil){
			empty = 0;
			isched.vmqt->qnext = up;
		}else{
			isched.vmq = up;
			empty = 1;
		}
		isched.vmqt = up;

		qwaits(&disvm, getcallerpc(&empty));
		up->state = Queueing;
		up->pc = getcallerpc(&empty);
		unlock(&isched.l);
		if(empty)
			wakeup(&isched.irend);
		sched();
		up->qlock = nil;
	}

	if(up->type == Interp) {
		p = up->iprog;
		up->iprog = nil;
		irestore(p);
	}
	else
		p = up->prog;

	p->state = Pready;
	p->link = isched.runhd;
	isched.runhd = p;
	if(p->link == nil)
		isched.runtl = p;
}

void
release(void)
{
	Proc *p, **pq;
	int f;

	if(up->type == Interp){
		if(up->iprog != nil)
			panic("Double release (Interp)?");
		up->iprog = isave();
	}else{
		if(((Prog *)up->prog)->state != Pready) panic("double release (GC)?");
		delrun(Prelease);
	}

	lock(&isched.l);
	if(*(pq = &isched.vmq) == nil && *(pq = &isched.idlevmq) == nil) {
		isched.idle = 1;
		vmowner(nil, 0);
		f = isched.creating;
		isched.creating = 1;
		unlock(&isched.l);
		if(f == 0 && !kproctry("dis", vmachine, nil, 0))
			isched.creating = 0;	/* see disneedvm */
		return;
	}
	if(pq == &isched.idlevmq)
		isched.nidlevm--;
	p = *pq;
	*pq = p->qnext;
	vmowner(p, p->pc);
	p->qlock = nil;		/* as qunlock does */
	unlock(&isched.l);

	ready(p);
}

/*
 * The process table was full (or the memory out) when the last Dis
 * process blocked, so nobody holds the VM.  That process goes on with its
 * system call all the same, and the VM is taken by the first one that
 * comes back from one (acquire finds it idle) or by the first process
 * that ends: the scheduler asks here and hands its slot over.  Called at
 * splhi with no lock: at worst there is one interpreter too many, which
 * startup() puts in the idle queue.
 */
int
disneedvm(void)
{
	if(!isched.idle || isched.creating)
		return 0;
	isched.creating = 1;
	return 1;
}

void
iyield(void)
{
	Proc *p;

	lock(&isched.l);
	p = isched.vmq;
	if(p == nil) {
		unlock(&isched.l);
		return;
	}
	isched.nyield++;
	isched.vmq = p->qnext;
	vmowner(p, p->pc);
	p->qlock = nil;		/* as qunlock does */

	if(up->iprog != nil)
		panic("iyield but iprog, type %d", up->type);
	if(up->type != Interp){
		static int once;
		if(!once++)
			print("tell charles: #%p->type==%d\n", up, up->type);
	}
	if(isched.nidlevm >= Maxidlevm){
		/* enough of them: this one gives its slot and stack back */
		unlock(&isched.l);
		ready(p);
		pexit("", 0);
	}
	up->qnext = isched.idlevmq;
	isched.idlevmq = up;
	isched.nidlevm++;

	up->state = Queueing;
	up->pc = getcallerpc(&p);
	unlock(&isched.l);
	ready(p);
	sched();
}

void
startup(void)
{
	int x;

	up->type = Interp;
	up->iprog = nil;

	lock(&isched.l);
	isched.creating = 0;
	if(isched.idle) {
		isched.idle = 0;
		vmowner(up, getcallerpc(&x));
		unlock(&isched.l);
		return;
	}
	if(isched.nidlevm >= Maxidlevm){
		unlock(&isched.l);
		pexit("", 0);
	}
	up->qnext = isched.idlevmq;
	isched.idlevmq = up;
	isched.nidlevm++;
	up->state = Queueing;
	up->pc = getcallerpc(&x);
	unlock(&isched.l);
	sched();
}

void
progexit(void)
{
	Prog *r;
	Module *m;
	int broken;
	char *estr, msg[ERRMAX+2*KNAMELEN];

#if defined(DISPROF) && !defined(DISPROFNOEXIT)
	/* o fim do prog e' o fim natural de um benchmark (bench.dis) */
	if(!disprodone && dispro_total > 0){
		disprodone = 1;
		disprodump();
	}
#endif
	estr = up->env->errstr;
	broken = 0;
	if(estr[0] != '\0' && strcmp(estr, Eintr) != 0 && strncmp(estr, "fail:", 5) != 0)
		broken = 1;

	r = up->iprog;
	if(r != nil)
		acquire();
	else
		r = currun();

	if(*estr == '\0' && r->flags & Pkilled)
		estr = "killed";

	m = R.M->m;
	if(broken)
		print("[%s] Broken: \"%s\"\n", m->name, estr);

	snprint(msg, sizeof(msg), "%d \"%s\":%s", r->pid, m->name, estr);

	if(up->env->debug != nil) {
		dbgexit(r, broken, estr);
		broken = 1;
		/* must force it to break if in debug */
	}else if(broken && (!keepbroken || strncmp(estr, "out of memory", 13)==0 || memusehigh()))
		broken = 0;	/* don't want them or short of memory */

	if(broken){
		tellsomeone(r, msg);
		r = isave();
		r->state = Pbroken;
		return;
	}

	gclock();
	destroystack(&R);
	delprog(r, msg);
	gcunlock();
}

void
disfault(void *reg, char *msg)
{
	Prog *p;

	USED(reg);

	if(strncmp(msg, Eintr, 6) == 0 || up == nil) {
		print("EMU: faults: %s\n", msg);
		panic("disfault");
	}
	if(up->type != Interp) {
		print("SYS: process %s faults: %s\n", up->text, msg);
		panic("disfault");
	}

	if(up->iprog != nil)
		acquire();

	p = currun();
	if(p == nil)
		panic("Interp faults with no dis prog");

	/* cause an exception in the dis prog. */
	error(msg);
}

void
vmachine(void*)
{
	Prog *r;
	Osenv *o;
	int cycles;

	startup();
#ifdef VMDEBUG
	/* off by default: it went out on the UART just as a program opened
	 * /dev/eia0, and the peer read it as the start of the 9P stream */
	print("vmachine: startup runhd=%p vmq=%p\n", isched.runhd, isched.vmq);
#endif

	while(waserror()) {
		if(up->type != Interp)
			panic("vmachine: non-interp kproc");
		if(up->iprog != nil)
			acquire();
		if(handler(up->env->errstr) == 0) {
			propex(currun(), up->env->errstr);
			progexit();
		}
		up->env = &up->defenv;
	}

	cycles = 0;
	for(;;) {
		if(tready(nil) == 0) {
#ifdef IDLEGC
			if(idlegcdue())
				execatidle();
#else
			execatidle();
#endif
			idlesleep();
			busygctick = MACHP(0)->ticks;
		}

		/*
		 * The count of slices below says little of a program that
		 * is always in system calls: one slice of it lasts tens of
		 * milliseconds, and the VM is never idle in between.  So
		 * the collector also goes by the clock while the VM does
		 * not sleep.
		 */
		if(MACHP(0)->ticks - busygctick >= MS2TK(Busygcgap))
			execatbusy();

		/*
		 * vmq has only those that want the VM.  One that computes
		 * with it released (Keyring's curves) wants the CPU alone,
		 * and a program that never sleeps kept it from ever ending.
		 */
		yieldtick();

		if(isched.vmq != nil && (isched.runhd == nil || ++cycles > 2)){
			iyield();
			cycles = 0;
		}

		r = isched.runhd;
		if(r != nil) {
			o = r->osenv;
			up->env = o;

			FPrestore(&o->fpu);
			r->xec(r);
			FPsave(&o->fpu);
			dissteps++;

			if(isched.runhd != nil)
			if(r == isched.runhd)
			if(isched.runhd != isched.runtl) {
				isched.runhd = r->link;
				r->link = nil;
				isched.runtl->link = r;
				isched.runtl = r;
			}
			up->env = &up->defenv;
			/*
			 * Fatia de GC entre passos da VM.
			 *
			 * CUIDADO (sessao de performance): aqui estava o maior
			 * custo de Limbo deste port.  A versao anterior chamava
			 * rungc() a CADA passo da VM (sem o contador), e cada
			 * chamada varre ate' `quanta' blocos do heap (50..750)
			 * -- com o heap na PSRAM, isso e' uma varredura de
			 * cabecalhos com cache miss por passo.  O emu chama de
			 * 256 em 256 passos (emu/port/dis.c: `(++gccounter&0xFF)
			 * == 0 || memlow()'); e' o que vale aqui agora.  O GC
			 * continua drenando no ocioso (execatidle()), que e' onde
			 * a Mesa passa a maior parte do tempo.
			 */
			gccounter++;
			if(isched.runhd != nil && ((gccounter & 0xFF) == 0 || memlow())){
				execatbusy();
			}
#ifdef DISPROF
			/*
			 * Uma linha por segundo (ticks de 10 ms) e o
			 * histograma uma vez: quando o primeiro prog sai
			 * (progexit) ou aos DISPROFMS de uptime.
			 */
			if(disprolast == 0){
				disprolast = MACHP(0)->ticks;
				disprolastn = dispro_total;
			}
			if(MACHP(0)->ticks - disprolast >= HZ){
				ulong dn;

				dn = dispro_total - disprolastn;
				print("dispro: t=%ludms n=%lud %lud instr/s\n",
					MACHP(0)->ticks*MS2HZ, dispro_total,
					dn*HZ/(MACHP(0)->ticks - disprolast));
				disprolast = MACHP(0)->ticks;
				disprolastn = dispro_total;
			}
			if(!disprodone && dispro_total > 0 &&
			   MACHP(0)->ticks >= DISPROFMS/MS2HZ){
				disprodone = 1;
				disprodump();
			}
#endif
		}
	}
}

void
disinit(void *a)
{
	Prog *p;
	Osenv *o;
	Module *root;
	char *initmod = a;

	if(waserror())
		panic("disinit error: %r");

	print("Initial Dis: \"%s\"\n", initmod);

	fmtinstall('D', Dconv);

	addclock0link(accountant, MS2HZ);

	FPinit();
	FPsave(&up->env->fpu);

	opinit();
	modinit();
	excinit();

	root = load(initmod);
	if(root == 0) {
		kgerrstr(up->genbuf, sizeof up->genbuf);
		panic("loading \"%s\": %s", initmod, up->genbuf);
	}

	p = schedmod(root);
	if(root->compiled)	/* prog/entry: native code (JIT), entry offset in bytes */
		print("disinit: root=%s compiled code=%p nprog=%d entry=%p (+%lud bytes)\n", root->name, root->prog, root->nprog, root->entry, (ulong)root->entry-(ulong)root->prog);
	else
		print("disinit: root=%s prog=%p nprog=%d entry=%p entryoff=%d\n", root->name, root->prog, root->nprog, root->entry, root->entry-root->prog);

	memmove(p->osenv, up->env, sizeof(Osenv));
	o = p->osenv;
	incref(o->pgrp);
	incref(o->fgrp);
	if(o->egrp != nil)
		incref(o->egrp);
	if(o->sigs != nil)
		incref(o->sigs);
	o->user = nil;
	kstrdup(&o->user, up->env->user);
	o->errstr = o->errbuf0;
	o->syserrstr = o->errbuf1;

	isched.idle = 1;

	if(kopen("#c/cons", OREAD) != 0)
		panic("failed to make fd0 from #c/cons");
	kopen("#c/cons", OWRITE);
	kopen("#c/cons", OWRITE);

	poperror();
	vmachine(nil);
}

void
pushrun(Prog *p)
{
	if(p->addrun != nil)
		panic("pushrun addrun");
	p->state = Pready;
	p->link = isched.runhd;
	isched.runhd = p;
	if(p->link == nil)
		isched.runtl = p;
}
