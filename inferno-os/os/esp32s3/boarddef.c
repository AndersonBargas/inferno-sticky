/*
 * Defaults for what a board may not have.
 *
 * The SoC code (beat.c, perf.c, profile.c, uart.c, main.c) talks to the
 * display and the touch screen when the board has them.  These weak
 * definitions are what a board without them gets: no framebuffer, no
 * panel counters, nothing to tune.  A board's own driver (epd.c,
 * screen.c, touch.c, ...) defines the strong symbol and wins at link
 * time; the Sticky's kernel links none of these.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	WEAK	__attribute__((weak))

/* display (screen.c / epd.c) */
WEAK ulong	epdflushcalls, epdflushnoepd, epdskiphash, epdskipaa,
		epdskipnofb, epdrefstart, epdrefdone;
WEAK int	dumpquiet;

WEAK ulong
screenmemsize(void)
{
	return 0;	/* no framebuffer to reserve below the stack */
}

WEAK int
screensetscale(int s)
{
	USED(s);
	return -1;	/* no screen: /data/scale is ignored */
}

WEAK void
fbdump(void)
{
	print("fbdump: board has no display\n");
}

WEAK uchar*
screenfb(int *w, int *h)
{
	*w = *h = 0;
	return nil;
}

WEAK char*
epdwatch(void)
{
	return nil;
}

WEAK void
epdsetquiet(int ms)
{
	USED(ms);
}

/* touch (touch.c) and pointer (port/devpointer.c) */
WEAK void
mousetrack(int b, int x, int y, int isdelta)
{
	USED(b, x, y, isdelta);
}

WEAK void
touchwakeset(int ms)
{
	USED(ms);
}

/* hooks of port/devpointer.c and port/devdraw.c, set by beat.c */
WEAK void	(*pointerhook)(int);
WEAK void	(*drawwritehook)(void);

/*
 * Light sleep (sleep.c).  A board without these hooks sleeps only on a
 * timer (`sleep N'): no wake pins, nothing to quiet, and no gauge, so
 * autosleep treats it as being on battery.
 */
WEAK ulong
boardsleepmask(void)
{
	return 0;	/* GPIOs that wake on a low level */
}

WEAK void
boardsleepprep(void)
{
}

/* a sleep is due (Power key, autosleep): 1 if a program takes it */
WEAK int
boardsleepdelegate(char *who)
{
	USED(who);
	return 0;
}

/* right at the wake, interrupts still masked: only register reads */
WEAK void
boardsleepwoke(ulong pins)
{
	USED(pins);
}

WEAK void
boardsleepdone(ulong pins)
{
	USED(pins);
}

WEAK char*
boardpinname(ulong pins)
{
	USED(pins);
	return "gpio";
}

WEAK int
boardonbattery(void)
{
	return -1;	/* 1 battery, 0 external power, -1 unknown */
}

WEAK ulong
boardinputs(void)
{
	return 0;	/* a counter that moves with every user input */
}
