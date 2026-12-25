/*
 * #t -- UART0 as a serial line, the Inferno way:
 *
 *   /dev/eia0        the byte stream.  Opening it takes the UART away
 *                    from the console (raw mode, see uart.c): input no
 *                    longer reaches the shell and kernel prints no longer
 *                    go out on the wire, so the line is clean for 9P.
 *                    Closing it gives the UART back to the console.
 *   /dev/eia0ctl     "b921600" sets the baud rate (the host must follow);
 *                    reading gives the same line as eia0status.
 *   /dev/eia0status  "b115200 raw=1 intr=1 rx=… drop=… ovf=… irq=…
 *                    keys=typed/dropped"
 *
 * On the reTerminal Sticky UART0 (GPIO43/44) is the USB-C port, through
 * a CH343P USB-UART bridge: the same cable that carries the console can
 * carry a 9P session.  On the Sticky:
 *
 *   mount -A /dev/eia0 /n/host        # a host serving 9P on the serial
 *   export / /dev/eia0 &              # or serve the Sticky's namespace
 *
 * and on the host a bridge from the tty to a TCP port (socat, for
 * instance) lets plan9port, Linux v9fs or a hosted Inferno speak to it.
 *
 * One opener at a time: a second open of eia0 gets "device or object
 * already in use".
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

extern int	uartraw, uartintrok;
extern Queue	*uartiq;
extern ulong	uartbaud, uartrxbytes, uartrxdrop, uartrxovf, uartintrs;
extern ulong	consrxchars, consrxdrop;
extern void	uartrawmode(int);
extern long	uartrawwrite(uchar*, long);
extern int	uartsetbaud(ulong);

enum {
	Qdir,
	Qdata,
	Qctl,
	Qstat,
};

static Dirtab uarttab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"eia0",		{Qdata, 0},		0,	0660,
	"eia0ctl",	{Qctl, 0},		0,	0660,
	"eia0status",	{Qstat, 0},		0,	0444,
};

static QLock	uartopenlk;
static int	uartopened;

static Chan*
uartattach(char *spec)
{
	return devattach('t', spec);
}

static Walkqid*
uartwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, uarttab, nelem(uarttab), devgen);
}

static int
uartstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, uarttab, nelem(uarttab), devgen);
}

static Chan*
uartopen(Chan *c, int omode)
{
	c = devopen(c, omode, uarttab, nelem(uarttab), devgen);
	if((ulong)c->qid.path == Qdata){
		qlock(&uartopenlk);
		if(uartopened){
			qunlock(&uartopenlk);
			c->flag &= ~COPEN;
			error(Einuse);
		}
		uartopened = 1;
		uartrawmode(1);
		qunlock(&uartopenlk);
	}
	return c;
}

static void
uartclose(Chan *c)
{
	if((ulong)c->qid.path == Qdata && (c->flag & COPEN)){
		qlock(&uartopenlk);
		uartrawmode(0);
		uartopened = 0;
		qunlock(&uartopenlk);
	}
}

static long
uartread(Chan *c, void *a, long n, vlong off)
{
	char buf[160];

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, uarttab, nelem(uarttab), devgen);
	case Qdata:
		return qread(uartiq, a, n);
	case Qctl:
	case Qstat:
		snprint(buf, sizeof buf, "b%lud raw=%d intr=%d rx=%lud drop=%lud ovf=%lud irq=%lud keys=%lud/%lud\n",
			uartbaud, uartraw, uartintrok, uartrxbytes, uartrxdrop,
			uartrxovf, uartintrs, consrxchars, consrxdrop);
		return readstr(off, a, n, buf);
	}
	error(Egreg);
	return 0;
}

static long
uartwrite(Chan *c, void *a, long n, vlong)
{
	char buf[32];
	ulong baud;

	switch((ulong)c->qid.path){
	case Qdata:
		return uartrawwrite(a, n);
	case Qctl:
		if(n >= sizeof buf)
			error(Ebadctl);
		memmove(buf, a, n);
		buf[n] = 0;
		if(buf[0] != 'b' && buf[0] != 'B')
			error(Ebadctl);
		baud = strtoul(buf+1, nil, 10);
		if(uartsetbaud(baud) < 0)
			error(Ebadarg);
		return n;
	}
	error(Eperm);
	return 0;
}

Dev uartdevtab = {
	't',
	"uart",

	devreset,
	devinit,
	devshutdown,
	uartattach,
	uartwalk,
	uartstat,
	uartopen,
	devcreate,
	uartclose,
	uartread,
	devbread,
	uartwrite,
	devbwrite,
	devremove,
	devwstat,
};
