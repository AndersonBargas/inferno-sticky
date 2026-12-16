/*
 * Random bytes for the kernel (/dev/random, nrand, TCP sequence numbers,
 * the local ports the IP stack picks).
 *
 * port/random.c fills its buffer from a PriBackground kproc whose counter
 * a clock callback samples; on this port that kproc never got CPU time
 * while the Dis machine was busy, so the first randomread() -- the IP
 * stack's first connect, via nrand() -- slept forever.
 *
 * The ESP32-S3 has a hardware generator instead: RNG_DATA_REG
 * (0x6003507C, TRM 27.4).  With the radio or the SAR ADC on it is a true
 * random source; without them it still mixes in internal noise.  Each
 * read is mixed with the cycle counter and a running state, so even a
 * generator that returned a constant (an emulator) gives a non-repeating
 * stream.  Never sleeps.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	RNGDATA	(*(volatile ulong*)0x6003507C)

static Lock	rlk;
static ulong	state;

static ulong
ccount(void)
{
	ulong c;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(c));
	return c;
}

static ulong
next(void)
{
	ulong r;

	r = RNGDATA;
	state = state*1103515245 + 12345 + (r ^ (ccount()<<7));
	return state ^ (r>>3) ^ (state>>16);
}

void
randominit(void)
{
	state = RNGDATA ^ ccount();
}

ulong
randomread(void *xp, ulong n)
{
	uchar *p;
	ulong i, w;

	p = xp;
	ilock(&rlk);
	for(i = 0; i < n; i += 4){
		w = next();
		if(n - i >= 4)
			memmove(p+i, &w, 4);
		else
			memmove(p+i, &w, n-i);
	}
	iunlock(&rlk);
	return n;
}
