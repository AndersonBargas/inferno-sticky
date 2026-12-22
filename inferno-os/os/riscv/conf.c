/*
 * Device table of an RV32 machine with a console and no display.  A
 * machine with more puts its own conf.c in its directory.  SMALLMEM (a
 * machine with only a few hundred KB) leaves the IP stack out: attaching
 * it takes 52 KB, and without it the shell fits.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "../ip/ip.h"

extern Dev consdevtab, dupdevtab, pipedevtab, rootdevtab, XXXdevtab, progdevtab, srvdevtab,
	envdevtab, ramfsdevtab, datafsdevtab, mntdevtab, ssldevtab, ipdevtab;

Dev *devtab[] =
{
	&consdevtab,
	&progdevtab,
	&srvdevtab,
	&envdevtab,
	&ramfsdevtab,	/* #R: RAM FS, on /tmp */
	&datafsdevtab,	/* #P: /data (empty and read-only without flash writes) */
	&rootdevtab,
	&XXXdevtab,
	&mntdevtab,	/* #M: 9P client */
	&dupdevtab,	/* #d: /fd */
	&ssldevtab,	/* #D: SSL record layer */
	&pipedevtab,	/* #|: pipes */
#ifndef SMALLMEM
	&ipdevtab,	/* #I: IP stack, on /net */
#endif
	nil
};

#ifndef SMALLMEM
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
#endif

void
links(void)
{
#ifndef SMALLMEM
	loopbackmediumlink();
	netdevmediumlink();
#endif
}
