/*
 * Processes that wait for each other (docs/health.md).
 *
 * The watchdog (esp32s3/health.c) sees a CPU that is held.  Here it is
 * free: some processes sleep in the queues of QLocks, each lock is held by
 * another of them, and nothing will ever wake them.  qlock.c keeps who
 * holds each QLock, and dis.c who runs the Dis VM (disvm), so the waits
 * make a graph where each process has at most one way out.
 *
 * lockwatch() reports, once, two shapes that cannot undo themselves:
 *
 *	a circle	each one waits for what the next one holds; a
 *			process that waits for its own lock is one too;
 *	a lock left	taken by a process that ended.
 *
 * A long wait alone is not reported: whoever reads the console holds its
 * lock until somebody types.  /dev/lockstat shows those as well.  It
 * prints, and gives the waits to the board to keep across a reset
 * (lockrecord): nothing is killed and nothing resets.
 *
 * Not seen: a wait in sleep() (a pipe, a 9P reply), because nobody knows
 * who would do the wakeup, and a writer that waits for several readers.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	Stuckms	= 10000,	/* a wait this long is looked at */
};

typedef struct Wait Wait;
struct Wait {
	Proc	*p;
	QLock	*q;
	ulong	pid;
	ulong	pc;		/* where it waits */
	ulong	ms;		/* for how long */
	ulong	owner;		/* pid */
	ulong	ownerpc;	/* where that one took it */
	int	told;
	int	left;		/* the owner ended */
	int	next;		/* the owner's own wait, -1 if it does not wait */
};

struct Lockstat
{
	Wait	*w;
	ulong	*pids;		/* of the live processes */
	int	n;
};

extern QLock	disvm;		/* dis.c */

ulong	ndeadlock;		/* reported since the boot */

static Lockstat	*watch;

Lockstat*
lockstatalloc(void)
{
	Lockstat *l;

	l = malloc(sizeof(Lockstat) + conf.nproc*(sizeof(Wait) + sizeof(ulong)));
	if(l == nil)
		return nil;
	l->w = (Wait*)(l+1);
	l->pids = (ulong*)(l->w + conf.nproc);
	l->n = 0;
	return l;
}

/*
 * The waits of this moment.  Only the copy is made with interrupts off.
 * A lock in use by a waiter cannot be freed, and whoever is in a queue is
 * not running, so with one processor the picture is whole.
 */
static void
snapshot(Lockstat *l)
{
	Proc *p;
	Wait *w;
	int i, j, np, s;

	np = 0;
	l->n = 0;
	s = splhi();
	for(i = 0; i < conf.nproc; i++){
		p = proctab(i);
		if(p->state == Dead)
			continue;
		l->pids[np++] = p->pid;
		if(p->state != Queueing || p->qlock == nil)
			continue;
		w = &l->w[l->n++];
		w->p = p;
		w->q = p->qlock;
		w->pid = p->pid;
		w->pc = p->qpc;
		w->ms = TK2MS(MACHP(0)->ticks - p->qsince);
		w->owner = p->qlock->qowner;
		w->ownerpc = p->qlock->qownerpc;
		w->told = p->qtold;
	}
	splx(s);

	for(i = 0; i < l->n; i++){
		w = &l->w[i];
		w->next = -1;
		w->left = 0;
		if(w->owner == 0)
			continue;
		for(j = 0; j < l->n; j++)
			if(l->w[j].pid == w->owner){
				w->next = j;
				break;
			}
		if(w->next >= 0)
			continue;
		for(j = 0; j < np && l->pids[j] != w->owner; j++)
			;
		w->left = j == np;
	}
}

/* the number of processes in the circle that i is part of, or 0 */
static int
circle(Lockstat *l, int i)
{
	int j, n;

	j = i;
	for(n = 1; n <= l->n; n++){
		j = l->w[j].next;
		if(j < 0)
			return 0;
		if(j == i)
			return n;
	}
	return 0;		/* it waits for a circle, outside it */
}

static char*
lockname(QLock *q, char *buf, int n)
{
	if(q == &disvm)
		return "the Dis VM";
	snprint(buf, n, "lock %#.8lux", (ulong)q);
	return buf;
}

static void
told(Wait *w)
{
	w->told = 1;
	if(w->p->pid == w->pid)
		w->p->qtold = 1;
}

/*
 * Every wait of a report is kept before the first is printed: the console
 * may be slow, or be what is stuck.
 */
static void
keepwait(Wait *w, int what)
{
	lockrecord(what, w->pid, w->p->text, w->pc,
		w->q == &disvm ? 0 : (ulong)w->q, w->owner, w->ownerpc);
}

static void
saywait(Wait *w)
{
	char buf[24];

	print("deadlock: %lud %s waits at %#.8lux for %s, taken by %lud at %#.8lux\n",
		w->pid, w->p->text, w->pc, lockname(w->q, buf, sizeof buf), w->owner, w->ownerpc);
}

static void
look(Lockstat *l, int i)
{
	Wait *w;
	int j, k, n;

	w = &l->w[i];
	if(w->left){
		/* one report for the lock, not one for each that waits for it */
		for(j = 0; j < l->n; j++)
			if(l->w[j].q == w->q && l->w[j].told){
				told(w);
				return;
			}
		ndeadlock++;
		keepwait(w, Lockleft);
		print("deadlock: a lock was left by a process that ended\n");
		saywait(w);
		told(w);
		return;
	}
	n = circle(l, i);
	if(n == 0)
		return;
	for(j = i, k = 0; k < n; k++, j = l->w[j].next)
		if(l->w[j].ms < Stuckms)
			return;		/* it will still be there */
	ndeadlock++;
	for(j = i, k = 0; k < n; k++, j = l->w[j].next)
		keepwait(&l->w[j], k == 0 ? n : Lockmore);
	if(n == 1)
		print("deadlock: a process waits for itself\n");
	else
		print("deadlock: %d processes wait for each other\n", n);
	for(j = i, k = 0; k < n; k++, j = l->w[j].next){
		saywait(&l->w[j]);
		told(&l->w[j]);
	}
}

/* once a second, by a process that takes no lock itself (uart.c) */
void
lockwatch(void)
{
	int i;

	if(watch == nil && (watch = lockstatalloc()) == nil)
		return;
	snapshot(watch);
	for(i = 0; i < watch->n; i++)
		if(!watch->w[i].told && watch->w[i].ms >= Stuckms)
			look(watch, i);
}

/* processes that wait for a lock, the VM apart */
int
nqlocked(void)
{
	Proc *p;
	int i, n;

	n = 0;
	for(i = 0; i < conf.nproc; i++){
		p = proctab(i);
		if(p->state == Queueing && p->qlock != nil && p->qlock != &disvm)
			n++;
	}
	return n;
}

/*
 * A line for each process that waits: pid, name, ms, where, for what, pid
 * of who holds it and where that one took it, and what is known of it.
 */
char*
lockstatstr(Lockstat *l, char *p, char *e)
{
	Wait *w;
	char buf[24], *s;
	int i;

	snapshot(l);
	for(i = 0; i < l->n; i++){
		w = &l->w[i];
		if(w->owner == 0)
			s = "unknown";
		else if(w->left)
			s = "ended";
		else if(circle(l, i))
			s = "deadlock";
		else if(w->next >= 0)
			s = "waits";
		else
			s = "alive";
		p = seprint(p, e, "%5lud %-14s %8lud %#.8lux '%s' %lud %#.8lux %s\n",
			w->pid, w->p->text, w->ms, w->pc,
			lockname(w->q, buf, sizeof buf), w->owner, w->ownerpc, s);
	}
	return p;
}
