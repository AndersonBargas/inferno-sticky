#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

#ifdef FAULTTEST
/*
 * locktest (port/faulttest.c) stops here, right after the lock is taken,
 * for longer than a clock tick: the window an interrupt can hit.
 */
Lock	*lockwindow;
#define	LOCKWINDOW()	if(l == lockwindow){ lockwindow = nil; delay(50); }else
#else
#define	LOCKWINDOW()
#endif

static void
lockloop(Lock *l, ulong pc)
{
	setpanic();
	print("lock loop 0x%lux key 0x%lux pc 0x%lux held by pc 0x%lux\n", l, l->key, pc, l->pc);
	panic("lockloop");
}

void
lock(Lock *l)
{
	int i, pri;
	ulong pc;

	pc = getcallerpc(&l);
	if(up == 0) {
		if (_tas(&l->key) != 0) {
			for(i=0; ; i++) {
				if(_tas(&l->key) == 0)
					break;
				if (i >= 1000000) {
					lockloop(l, pc);
					break;
				}
			}
		}
		l->pc = pc;
		return;
	}

	/*
	 * The priority goes up BEFORE the test-and-set.  Raised after it,
	 * there is a window of a few instructions in which the process holds
	 * the lock at its own priority: a clock tick there that wakes a
	 * higher-priority process (etherread4, the Wi-Fi tasks, the
	 * microphone) switches to it from the interrupt, and if that one
	 * wants the same lock it spins below, sched() picks it again every
	 * time because the holder ranks lower, and after 1000 turns the
	 * kernel panics with "lockloop".
	 */
	pri = up->pri;
	for(i=0; ; i++) {
		up->pri = PriLock;
		if(_tas(&l->key) == 0)
			break;
		up->pri = pri;
		if (i >= 1000) {
			lockloop(l, pc);
			break;
		}
		if(conf.nmach == 1 && up->state == Running && islo()) {
			up->pc = pc;
			sched();
		}
	}
	LOCKWINDOW();
	l->pri = pri;
	l->pc = pc;
}

/*
 * While set, unlock() does not hand the CPU to a higher-priority process
 * it just readied; the switch happens at the next tick or sleep instead.
 * The WiFi glue (esp32s3/wifi/osi.c) sets it around wakeup() calls made
 * from inside the blob: a sched() there, under the blob's windowed
 * frames, leaves the window spill table inconsistent.
 */
int	nopreempt;

void
ilock(Lock *l)
{
	ulong x, pc;
	int i;

	pc = getcallerpc(&l);
	x = splhi();
	for(;;) {
		if(_tas(&l->key) == 0) {
			l->sr = x;
			l->pc = pc;
			return;
		}
		if(conf.nmach < 2)
			panic("ilock: no way out: pc 0x%lux: lock 0x%lux held by pc 0x%lux", pc, l, l->pc);
		for(i=0; ; i++) {
			if(l->key == 0)
				break;
			clockcheck();
			if (i > 100000) {
				lockloop(l, pc);
				break;
			}
		}
	}
}

int
canlock(Lock *l)
{
	int pri;

	pri = 0;
	if(up){			/* before the test-and-set: see lock() */
		pri = up->pri;
		up->pri = PriLock;
	}
	if(_tas(&l->key)){
		if(up)
			up->pri = pri;
		return 0;
	}
	if(up)
		l->pri = pri;
	l->pc = getcallerpc(&l);
	return 1;
}

void
unlock(Lock *l)
{
	int p;

	if(l->key == 0)
		print("unlock: not locked: pc %lux\n", getcallerpc(&l));
	p = l->pri;
	l->pc = 0;
	l->key = 0;
	coherence();
	if(up){
		up->pri = p;
		if(up->state == Running && !nopreempt && anyhigher())
			sched();
	}
}

void
iunlock(Lock *l)
{
	ulong sr;

	if(l->key == 0)
		print("iunlock: not locked: pc %lux\n", getcallerpc(&l));
	sr = l->sr;
	l->pc = 0;
	l->key = 0;
	coherence();
	splxpc(sr);
}
