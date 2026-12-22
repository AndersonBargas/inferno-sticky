/*
 * The HZ tick, delays and CPU accounting.  The time itself comes from the
 * machine: machus() and machtimerinit().
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

typedef struct Clock0link Clock0link;
struct Clock0link {
	void	(*f)(void);
	Clock0link	*link;
};

static Clock0link	*clock0link;
static Lock	clock0lock;
static int	clockok;

uvlong	cpuidleus;

Timer*
addclock0link(void (*f)(void), int ms)
{
	Clock0link *lp;

	USED(ms);			/* called on every tick, as in js/pxa */
	lp = malloc(sizeof(Clock0link));
	if(lp == nil){
		print("addclock0link: out of memory\n");
		return nil;
	}
	lp->f = f;
	ilock(&clock0lock);
	lp->link = clock0link;
	clock0link = lp;
	iunlock(&clock0lock);
	return nil;
}

/* interrupt level: must not sleep */
void
clocktick(Ureg *ur)
{
	Clock0link *lp;

	m->ticks++;
	if(m->proc != nil)
		m->proc->pc = ur->pc;
	stackcheck(m->proc);
	checkalarms();
	if(canlock(&clock0lock)){
		for(lp = clock0link; lp != nil; lp = lp->link)
			lp->f();
		unlock(&clock0lock);
	}
}

void
clockinit(void)
{
	m->ticks = 0;
	machtimerinit();
	clockok = 1;
}

void
clockcheck(void)
{
}

uvlong
perfnowus(void)
{
	return machus();
}

void
microdelay(int us)
{
	uvlong t;

	t = machus();
	while(machus() - t < us)
		;
}

void
delay(int ms)
{
	microdelay(ms*1000);
}

/*
 * runproc() calls this at splhi with nothing to run.  wfi returns on a
 * pending interrupt even with MIE clear, so one that arrives between the
 * run-queue check and the wfi is not lost; spllo then takes it.
 */
void
idlehands(void)
{
	uvlong t;

	if(!clockok)
		return;
	t = machus();
	__asm__ __volatile__("wfi" ::: "memory");
	cpuidleus += machus() - t;
	spllo();
}

/* sched() around every process switch: the slice a process ran */
void
cpuin(Proc *p)
{
	p->cpuin = machus();
}

void
cpuout(Proc *p)
{
	if(p->cpuin != 0)
		p->cpuus += machus() - p->cpuin;
	p->cpuin = 0;
}
