/*
 * perf.c -- boot timestamps and drawing-path profile.
 *
 * PERFORMANCE (latency) session.  Two questions:
 *
 *   1. from RST to the first pixel on the panel: where do the seconds go?
 *   2. from the touch read to the new card: how much is decision, drawing,
 *      epd wait and refresh?
 *
 * The clock is the SoC's SYSTIMER (UNIT0, 16 MHz), the same as epd.c/beat.c,
 * but read HERE without depending on epdinit: the first marks are before
 * any console driver, and the SYSTIMER counter starts at chip reset -- so
 * the main() mark already includes ROM + bootloader.  That number is the
 * "reset -> app" that nobody measures.
 *
 * The dump is ONE line (the console at 115200 costs ~87 us per byte: a
 * 120-byte line is 10 ms, and it is not worth spending more than that on
 * the critical path).  It comes out at the end of the first refresh (the
 * "first pixel") or, if the panel does not answer, on the 5th beat (25 s).
 *
 * Without SYSTIMER (QEMU does not emulate the counter properly) the
 * numbers come out as 0 and nothing else changes: perfnowus() returns 0
 * and all marks stay 0, which the dump shows as "(sem relogio)".
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	SYSTIMER	= 0x60023000,
	STCONF		= 0x00,		/* CLK_EN bit31, UNIT0_WORK_EN bit30 */
	STUNIT0_OP	= 0x04,		/* UPDATE bit30 (W), VALUE_VALID bit29 */
	STUNIT0_VALUE_LO = 0x44,
	STTICKUS	= 16,		/* 16 ticks por microssegundo */
	STCLKEN		= 1UL<<31,
	STWORKEN	= 1UL<<30,
	STUPDATE	= 1UL<<30,
	STVALID		= 1UL<<29,

	NMARK		= 24,
	NDRAW		= 2,		/* 0 = retangulo ('d'), 1 = string ('s'/'x') */
};

typedef struct Mark Mark;
struct Mark {
	char	*name;
	ulong	us;
};

/* Dis GC counters (gc.c): the Limbo cost of this port was here --
 * rungc() at every VM step instead of 1 every 256 (see dis.c) */
extern ulong gcnruns, gcsweeps, gcepochs;

static Mark	marks[NMARK];
static int	nmarks;
static int	perfok;		/* the SYSTIMER counts */
static int	perfdead;	/* we already gave up waiting for VALID */
static int	dumped;
static char	*zeroname = "?";

/*
 * Drawing-path counters (devdraw.c): how many calls, how much memdraw
 * cost and how much dstflush cost (= flushmemscreen -> epdmarkdirty),
 * which is where a refresh can be triggered in the middle of a drawing
 * burst.
 */
static struct {
	ulong	n;		/* chamadas */
	ulong	memus;		/* time inside memdraw */
	ulong	flushus;	/* time inside dstflush */
	ulong	npx;		/* pixels (area of the rectangle) */
	ulong	nch;		/* runes (so' texto) */
} drawprof[NDRAW];

/*
 * Read the UNIT0 counter.  The hardware only updates VALUE_LO/HI when
 * UPDATE is triggered; without the snapshot the registers can stay frozen
 * (that is what happened in the prof1 of round 63).
 */
static int
stsamp(void)
{
	volatile ulong *op;
	int i;

	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			return 0;
	return -1;
}

/*
 * UNIT0 counts 16 MHz ticks in a 32-bit register, so the microsecond value
 * wraps every 2^28 us (~268 s).  Everything here wants a monotonic clock
 * (the drawing profile and the Dis idle share are differences; a wrapped
 * read would turn a short interval into a huge one), so the full wraps are
 * accumulated.  Only this driver and the epd enable UNIT0, and neither ever
 * resets it, so a decrease is a real wrap.
 */
static uvlong	perfwrap;	/* voltas completas do contador (2^28 us) */

uvlong
perfnowus(void)
{
	static ulong last;
	ulong v;
	uvlong t;
	int s;

	if(perfdead)
		return perfwrap + last;
	/*
	 * splhi: the kernel print stamps its UART lines with this clock and
	 * print also runs from interrupts; an interrupt landing between the
	 * read and `last = v' would see a "wrap" and push the clock 268 s.
	 */
	s = splhi();
	if(!perfok){
		/*
		 * Turn the clock on at the first call (idempotent and side-effect free:
		 * epdinit does the same later).  That way the main() mark is already
		 * valid.
		 */
		*(volatile ulong*)(SYSTIMER+STCONF) |= STCLKEN|STWORKEN;
		perfok = 1;
	}
	if(stsamp() == 0){
		v = *(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_LO)/STTICKUS;
		if(v < last)
			perfwrap += 1UL << 28;
		last = v;
	}
	t = perfwrap + last;
	splx(s);
	return t;
}

void
perfmark(char *name)
{
	if(nmarks < NMARK){
		marks[nmarks].name = name;
		marks[nmarks].us = perfnowus();
		nmarks++;
	}
}

/*
 * Snapshot of the drawing path (devdraw.c calls it for every 'd' and 's').
 */
void
perfdraw(int kind, ulong memus, ulong flushus, long npx, int nch)
{
	if(kind < 0 || kind >= NDRAW)
		return;
	drawprof[kind].n++;
	drawprof[kind].memus += memus;
	drawprof[kind].flushus += flushus;
	if(npx > 0)
		drawprof[kind].npx += npx;
	if(nch > 0)
		drawprof[kind].nch += nch;
}

/*
 * A single line.  The absolute `us' is since chip reset; the `+ms' is the
 * delta to the previous mark -- it answers "where do the seconds go"
 * without arithmetic when reading the log.
 */
void
perfdump(void)
{
	ulong base, prev;
	int i;

	if(dumped)
		return;
	dumped = 1;
	base = prev = 0;
	if(nmarks == 0)
		return;
	/*
	 * The kernel print has a PRINTSIZE cap (256 B) per call -- a single line
	 * with the 15 marks was cut in half ("late0="), and before that the marks
	 * came out in separate prints and `lateinit' (touch/sensors) interleaved
	 * lines in the middle of the numbers (seen in QEMU and on silicon in
	 * `ref1').  Solution: 3 lines of <= 5 marks, each atomic (uartputs has a
	 * lock).
	 */
	{
		static char b[256];
		int i, k, n;

		for(k = 0, i = 0; i < nmarks; k++){
			n = 0;
			b[0] = 0;
			if(k == 0)
				n = snprint(b, sizeof b - 1, "perf: boot(us desde o RST)");
			else
				n = snprint(b, sizeof b - 1, "perf: boot/%d", k + 1);
			for(; i < nmarks && i < (k + 1) * 5; i++){
				if(i == 0)
					base = prev = marks[i].us;
				n += snprint(b + n, sizeof b - 1 - n, " %s=%lud(+%lud)",
					marks[i].name ? marks[i].name : zeroname,
					marks[i].us, i == 0 ? 0UL : marks[i].us - prev);
				prev = marks[i].us;
			}
			if(i >= nmarks)
				snprint(b + n, sizeof b - 1 - n, " | reset->app=%ludms\n",
					base/1000);
			else
				snprint(b + n, sizeof b - 1 - n, "\n");
			print("%s", b);
		}
	}
	print("perf: desenho ret=%lud(%ludus mem %ludus flush %ludpx) txt=%lud(%ludus mem %ludus flush %ludrunes) flush=%lud ref=%lud\n",
		drawprof[0].n, drawprof[0].memus, drawprof[0].flushus, drawprof[0].npx,
		drawprof[1].n, drawprof[1].memus, drawprof[1].flushus, drawprof[1].nch,
		epdflushcalls, epdrefstart);
	print("perf: gc fatias=%lud varreduras=%lud epocas=%lud\n",
		gcnruns, gcsweeps, gcepochs);
}
