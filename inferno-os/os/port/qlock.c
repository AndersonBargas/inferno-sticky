#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

/*
 * Who holds each lock, and since where, is kept for lockstat.c, which looks
 * for processes that wait for each other.  A lock may be released by a
 * process that did not take it, so nothing here depends on the owner.
 */
static void
setowner(QLock *q, ulong pc)
{
	q->qowner = up != nil ? up->pid : 0;
	q->qownerpc = pc;
}

/* up, about to sleep in a queue, waits for q */
void
qwaits(QLock *q, ulong pc)
{
	up->qpc = pc;
	up->qsince = MACHP(0)->ticks;
	up->qtold = 0;
	up->qlock = q;
}

static void
qlockpc(QLock *q, ulong pc)
{
	Proc *p, *mp;

	lock(&q->use);
	if(!q->locked) {
		q->locked = 1;
		setowner(q, pc);
		unlock(&q->use);
		return;
	}
	p = q->tail;
	mp = up;
	if(p == 0)
		q->head = mp;
	else
		p->qnext = mp;
	q->tail = mp;
	mp->qnext = 0;
	qwaits(q, pc);
	mp->state = Queueing;
	unlock(&q->use);
	sched();
	up->qlock = nil;
}

static int
canqlockpc(QLock *q, ulong pc)
{
	if(!canlock(&q->use))
		return 0;
	if(q->locked){
		unlock(&q->use);
		return 0;
	}
	q->locked = 1;
	setowner(q, pc);
	unlock(&q->use);
	return 1;
}

void
qlock(QLock *q)
{
	qlockpc(q, getcallerpc(&q));
}

int
canqlock(QLock *q)
{
	return canqlockpc(q, getcallerpc(&q));
}

void
qunlock(QLock *q)
{
	Proc *p;

	lock(&q->use);
	p = q->head;
	if(p) {
		q->head = p->qnext;
		if(q->head == 0)
			q->tail = 0;
		q->qowner = p->pid;
		q->qownerpc = p->qpc;
		p->qlock = nil;		/* it waits no more: not for itself (lockstat.c) */
		unlock(&q->use);
		ready(p);
		return;
	}
	q->locked = 0;
	q->qowner = 0;
	unlock(&q->use);
}

/*
 * One more reader, with l locked.  The first blocks the writers.  With
 * more than one nobody can tell who is left: k has no known owner then.
 */
static void
addreader(RWlock *l, ulong pc)
{
	l->readers++;
	if(!canqlockpc(&l->k, pc))
		l->k.qowner = 0;
}

void
rlock(RWlock *l)
{
	ulong pc;

	pc = getcallerpc(&l);
	qlockpc(&l->x, pc);	/* wait here for writers and exclusion */
	lock(l);
	addreader(l, pc);
	unlock(l);
	qunlock(&l->x);
}

/* same as rlock but punts if there are any writers waiting */
int
canrlock(RWlock *l)
{
	ulong pc;

	pc = getcallerpc(&l);
	if (!canqlockpc(&l->x, pc))
		return 0;
	lock(l);
	addreader(l, pc);
	unlock(l);
	qunlock(&l->x);
	return 1;
}

void
runlock(RWlock *l)
{
	lock(l);
	if(--l->readers == 0)	/* last reader out allows writers */
		qunlock(&l->k);
	unlock(l);
}

void
wlock(RWlock *l)
{
	ulong pc;

	pc = getcallerpc(&l);
	qlockpc(&l->x, pc);	/* wait here for writers and exclusion */
	qlockpc(&l->k, pc);	/* wait here for last reader */
}

void
wunlock(RWlock *l)
{
	qunlock(&l->k);
	qunlock(&l->x);
}
