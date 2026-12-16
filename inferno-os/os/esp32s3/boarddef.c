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
	print("fbdump: placa sem tela\n");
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

/* touch (touch.c) */
WEAK void
touchwakeset(int ms)
{
	USED(ms);
}

/* hooks of port/devpointer.c and port/devdraw.c, set by beat.c */
WEAK void	(*pointerhook)(int);
WEAK void	(*drawwritehook)(void);
