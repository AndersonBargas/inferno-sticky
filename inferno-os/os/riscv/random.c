/*
 * Random bytes for the kernel (/dev/random, nrand, the IP stack), from
 * machrandom() mixed with the clock.  Never sleeps.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

static Lock	rlk;
static ulong	state;

static ulong
next(void)
{
	ulong r;

	r = machrandom();
	state = state*1103515245 + 12345 + (r ^ ((ulong)machus()<<7));
	return state ^ (r>>3) ^ (state>>16);
}

void
randominit(void)
{
	state = machrandom() ^ (ulong)machus();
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
		memmove(p+i, &w, n-i >= 4 ? 4 : n-i);
	}
	iunlock(&rlk);
	return n;
}
