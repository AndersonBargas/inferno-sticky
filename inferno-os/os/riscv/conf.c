/*
 * Device table of an RV32 machine with a console and, with DISPLAY
 * defined, a screen.  A machine with more puts its own conf.c in its
 * directory.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "../ip/ip.h"

extern Dev consdevtab, dupdevtab, pipedevtab, rootdevtab, XXXdevtab, progdevtab, srvdevtab,
	envdevtab, ramfsdevtab, datafsdevtab, mntdevtab, ssldevtab, ipdevtab,
	drawdevtab, pointerdevtab;

#ifdef BOARDDEV
extern Dev BOARDDEV;
#endif

Dev *devtab[] =
{
	&consdevtab,
	&progdevtab,
	&srvdevtab,
	&envdevtab,
#ifdef DISPLAY
	&drawdevtab,	/* #i: /dev/draw */
	&pointerdevtab,	/* #m: /dev/pointer */
#endif
#ifdef BOARDDEV
	&BOARDDEV,	/* #B: the board's own */
#endif
	&ramfsdevtab,	/* #R: RAM FS, on /tmp */
	&datafsdevtab,	/* #P: /data (empty and read-only without flash writes) */
	&rootdevtab,
	&XXXdevtab,
	&mntdevtab,	/* #M: 9P client */
	&dupdevtab,	/* #d: /fd */
	&ssldevtab,	/* #D: SSL record layer */
	&pipedevtab,	/* #|: pipes */
	&ipdevtab,	/* #I: IP stack, on /net */
	nil
};

extern void loopbackmediumlink(void);
extern void netdevmediumlink(void);
extern void tcpinit(Fs*), udpinit(Fs*), ipifcinit(Fs*), icmpinit(Fs*), icmp6init(Fs*);

void (*ipprotoinit[])(Fs*) = {
	ipifcinit,
	tcpinit,
	udpinit,
	icmpinit,
	icmp6init,
	nil
};

void
links(void)
{
	loopbackmediumlink();
	netdevmediumlink();
}
