/*
 * Driver for the window test (round 69).  See wtest.c for the windowed
 * side; here everything is call0.
 *
 * psram_romcall builds the window and does callx8: it is the same path the
 * kernel uses to call ROM/PSRAM.  The test enters through it with 24
 * levels of recursion -- the ninth call8 overflows the LX7's 8 windows and
 * goes through the trap.S handlers.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#ifndef WTESTDEPTH
#define WTESTDEPTH 24
#endif

extern ulong	psram_romcall(void *fn, ulong *args, ulong *save);
extern int	wtest(int n, int seed);
void	wmems32test(void);

int	wintestfail;

/*
 * Run the test once.  Returns 0 if all 24 levels came back with intact
 * registers, -1/-2 (from wtest) or -3 (the callx8 did not return the
 * argument) if something was lost.
 */
int
wintestrun(void)
{
	ulong args[4], save[4];
	int r;

	args[0] = WTESTDEPTH;
	args[1] = 0x5a5a1234;
	args[2] = 0;
	args[3] = 0;
	save[0] = save[1] = save[2] = save[3] = 0;

	r = (int)psram_romcall((void*)wtest, args, save);
	if(r != (int)args[1])
		return r < 0 ? r : -3;
	return 0;
}

/* test kproc: 200 rounds with the clock interrupting in the middle */
void
wintestkproc(void *arg)
{
	int i, r, nfail;

	USED(arg);
	{
		ulong sp;
		asm volatile("mov %0, a1" : "=r"(sp));
		print("wintest: sp=%p aligned=%d\n", sp, (sp & 15) == 0);
	}
	nfail = 0;
	for(i = 0; i < 200; i++){
		r = wintestrun();
		if(r != 0){
			nfail++;
			if(nfail <= 4)
				print("wintest: round %d failed r=%d\n", i, r);
		}
		delay(5);
		sched();		/* let the tick in between rounds */
	}
	wintestfail = nfail;
	print("wintest: 24 call8 x 200 rounds: %s (%d failures)\n",
		nfail == 0 ? "ok" : "FAILED", nfail);
	for(;;){
		delay(100);
		sched();
	}
}

