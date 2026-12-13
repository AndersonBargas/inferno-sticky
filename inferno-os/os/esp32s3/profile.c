/*
 * Energy profiles of the Sticky (round 83).
 *
 * Card 09 ("energia") asked for a profile selector, and the profile must
 * have an EFFECT, not just a label.  This port has no light sleep (not
 * implemented, on purpose: see docs/port-plan.md §83), so what is left
 * for the profile to really change is:
 *
 *   cpu     CPU frequency: 80 or 160 MHz (clock.c, cpuset).  It is the
 *           coarsest knob: the Limbo interpreter, the epd wait loops and
 *           the whole drawing path scale with it.  Measured on silicon
 *           (round 63): in the epd, sending the planes drops from 221 ms
 *           to 69 ms per plane (3x, not 2x -- the SPI wait loop is
 *           CPU-bound).
 *   beat    period of the `beat: ...' line on the console (beat.c,
 *           beatset).  5 s -> 2 s is more log (and more UART), 10 s is
 *           less.
 *   wake    idle wake interval of the GT911 (touch.c, touchwakeset): how
 *           often the touch kproc pulses INT to find out whether the chip
 *           is alive.  Short = the first touch after a pause shows up
 *           sooner; long = less current in the touch.
 *   quiet   silence window of the epd (epd.c, epdsetquiet): how long the
 *           panel waits for drawing to stop before sending the image.
 *           Long = fewer refreshes (less energy, more delay); short =
 *           more refreshes (a more "alive" interface, more energy).
 *
 * Mesa's refresh policy (one refresh per window, newest content) is NOT
 * here: it belongs to the client (mesa.b) and the profile only adjusts the
 * clock/environment window.  See docs/port-plan.md §83.
 *
 * The state is an integer (ProfEco/ProfBal/ProfPerf) without persistence:
 * a reboot goes back to the default (equilibrado).  Storing it in /data
 * would require writing the `data' partition, which is still unconfirmed
 * on silicon (§81.10) -- and a profile that lies about surviving and does
 * not survive is worse than an honestly volatile profile.
 *
 * /dev/power (devsensors.c) reads profstr() and writes profset(); card 09
 * uses both.  `echo desempenho > /dev/power` in the shell does the same.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

int	powprofile = ProfBal;

static char *profnames[Nprof] = {
	"econômico",
	"equilibrado",
	"desempenho",
};

/* (cpu MHz, beat ms, wake ms, quiet ms) */
static struct {
	int	mhz;
	int	beatms;
	int	wakems;
	int	quietms;
} proftab[Nprof] = {
	[ProfEco]	= {  80, 10000, 10000, 250 },
	[ProfBal]	= { 160,  5000,  5000, 150 },
	[ProfPerf]	= { 160,  2000,  1000, 100 },
};

char*
profnth(int n)
{
	if(n < 0 || n >= Nprof)
		return "?";
	return profnames[n];
}

int
profidx(char *s)
{
	int i;

	for(i = 0; i < Nprof; i++)
		if(strcmp(s, profnames[i]) == 0)
			return i;
	/* short aliases: these are what the buttons of card 09 show */
	if(strcmp(s, "eco") == 0 || strcmp(s, "economico") == 0)
		return ProfEco;
	if(strcmp(s, "bal") == 0 || strcmp(s, "equilibrado") == 0 ||
	   strcmp(s, "balanced") == 0)
		return ProfBal;
	if(strcmp(s, "perf") == 0 || strcmp(s, "desempenho") == 0)
		return ProfPerf;
	return -1;
}

/*
 * Apply profile n.  Idempotent: calling again with the same n reapplies
 * the four knobs (cheap: cpuset returns immediately if the frequency is
 * already the requested one).  Returns 0.
 */
static int
profapply(int n)
{
	if(n < 0 || n >= Nprof)
		return -1;
	powprofile = n;
	/* CPU first: it is what changes the cost of everything else */
	cpuset(proftab[n].mhz);
	beatset(proftab[n].beatms);
	touchwakeset(proftab[n].wakems);
	epdsetquiet(proftab[n].quietms);
	return 0;
}

int
profset(char *name)
{
	int n;

	n = profidx(name);
	if(n < 0)
		return -1;
	return profapply(n);
}

/*
 * Boot default.  "equilibrado" = 160 MHz: the silicon of this unit already
 * ran 160 MHz (round 63, `CPUMHZ=160`) and the gain is large on touch
 * (compose and epd planes).  The `PROFILE=eco` Makefile knob allows
 * building an 80 MHz image without touching the code -- useful if a unit
 * ever appears that cannot raise the PLL.
 */
int
profinit(void)
{
#ifndef PROFILE
#define	PROFILE	"equilibrado"
#endif
	int n;

	n = profidx(PROFILE);
	if(n < 0)
		n = ProfBal;
	profapply(n);
	return 0;
}

/*
 * Text of /dev/power.  One key=value line, no commas, so the shell and
 * Mesa can read it with the same simple parser as /dev/battery:
 *
 *   profile=equilibrado cpu=160 beat=5000 wake=5000 quiet=150 uptime=123456ms
 *
 * `uptime` comes from the kernel clock (clockuptimems), not from the RTC:
 * it is the time since clockinit, which is what matters for "how long has
 * it been on".
 */
char*
profstr(char *buf, int n)
{
	snprint(buf, n, "profile=%s cpu=%d beat=%d wake=%d quiet=%d uptime=%ludms\n",
		profnames[powprofile], clockmhz, proftab[powprofile].beatms,
		proftab[powprofile].wakems, proftab[powprofile].quietms,
		clockuptimems());
	return buf;
}
