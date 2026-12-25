/*
 * #F: /dev/faultctl, failures of I2C, of the flash, of the e-ink panel and
 * of the light sleep made on purpose, to test what the kernel and the
 * programs do then.  Only in an image built with FAULTTEST=1 (esp32s3.mk),
 * never in a release: this file is not linked otherwise, and
 * scripts/mkrelease.py refuses a kernel that has it.  scripts/faultio-qemu.py
 * and scripts/sleeptest-qemu.py use it.
 *
 * A write is one command:
 *
 *	i2c nack N [count [addr]]	the chip does not ACK its address
 *	i2c timeout N [count [addr]]	it holds SCL low until the driver gives up
 *	flash writefail N [count]	the program returns an error, nothing written
 *	flash writelost N [count]	the chip ignores the program; no error
 *	flash writebit N [count]	one bit is not programmed; no error
 *	flash erasefail N [count]	the erase returns an error, nothing erased
 *	flash eraselost N [count]	the chip ignores the erase; no error
 *	flash readfail N [count]	the read returns an error
 *	flash readbit N [count]		one bit comes back wrong; no error
 *	epd norise N [count]		the panel ignores the start of a
 *					waveform: BUSY does not rise
 *	epd timeout N [count]		BUSY never falls, as the driver sees it;
 *					what was left of the image is not driven
 *	epd spifail N [count]		SPI2 does not finish a transfer
 *	sleep error N [count [step]]	the step raises an error
 *	sleep hold N [count [step]]	it waits HOLDMS, for a test to kill the
 *					process that asked for the sleep
 *	sleep reject N [count]		the chip refuses to sleep
 *	sleep woke N [count]		it slept the whole time that was asked
 *					for, in no time (QEMU never sleeps)
 *	seed S				of the failures by chance
 *	reset				no failures, counters at 0, seed 1
 *
 * N is the operation that fails, counted from the command (1 = the next
 * one), with the count-1 after it; count is 1 when absent, and 0 is every
 * one until `reset'.  N 0 turns that failure off.  `P%' instead of N makes
 * each operation fail with a chance of P in 100, count failures at most
 * (absent: no limit).  The same seed and the same operations fail at the
 * same places: the draw depends on nothing but the seed, the kind of
 * failure and the number of the operation.
 *
 * An operation is
 *	i2c	one transaction that goes to the bus, START to STOP, of any
 *		address or only of addr.  A call refused because the address is
 *		disabled is none.
 *	flash	one command to the chip, of /data or of an update: a program
 *		of up to 64 bytes, the erase of a 4 KB sector, a read of up to
 *		60 bytes.  A record of /data takes several.
 *	sleep	error, hold: one step, of any kind or only of kind `step' (Step*
 *		of fns.h); reject, woke: one request to the chip.
 *
 *	epd	(the Sticky's epd.c) norise: one start of an image's waveform;
 *		a partial has five, a full one.  timeout: one wait for BUSY to
 *		fall, those of the reset and the power-off too.  spifail: one
 *		transfer of up to 64 bytes over SPI2; after the first failure
 *		the driver goes to bit-bang until the reboot, which has none.
 *
 * What the silicon does on a bad write or erase is `lost' or `bit': the
 * driver does not see it (flashwr.c).  `fail' tests the callers.
 *
 * A read says the seed, the operations since the reset, and for each
 * failure used since then the operations it saw, those it made fail and the
 * numbers of the first ones.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	Qdir,
	Qctl,

	NFIRST	= 8,
	HOLDMS	= 5000,
};

static Dirtab faulttab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"faultctl",	{Qctl, 0},		0,	0600,
};

typedef struct Point Point;
struct Point {
	char	*dev;
	char	*name;
	int	class;

	int	on;
	ulong	at;		/* the first operation that fails; 0: by chance */
	ulong	chance;		/* in 100 */
	ulong	count;		/* 0: no limit */
	ulong	addr;		/* 0: any */

	ulong	seen;
	ulong	failed;
	ulong	first[NFIRST];
};

/* indexed by the Fault* of fns.h */
static Point points[] = {
[FaultNack]		{ "i2c",	"nack",		FaultI2c },
[FaultTimeout]		{ "i2c",	"timeout",	FaultI2c },
[FaultWritefail]	{ "flash",	"writefail",	FaultProg },
[FaultWritelost]	{ "flash",	"writelost",	FaultProg },
[FaultWritebit]		{ "flash",	"writebit",	FaultProg },
[FaultErasefail]	{ "flash",	"erasefail",	FaultErase },
[FaultEraselost]	{ "flash",	"eraselost",	FaultErase },
[FaultReadfail]		{ "flash",	"readfail",	FaultRead },
[FaultReadbit]		{ "flash",	"readbit",	FaultRead },
[FaultNorise]		{ "epd",	"norise",	FaultUpdate },
[FaultBusy]		{ "epd",	"timeout",	FaultWait },
[FaultSpifail]		{ "epd",	"spifail",	FaultSpi },
[FaultError]		{ "sleep",	"error",	FaultStep },
[FaultHold]		{ "sleep",	"hold",		FaultStep },
[FaultReject]		{ "sleep",	"reject",	FaultChip },
[FaultWoke]		{ "sleep",	"woke",		FaultChip },
};

static ulong	seed = 1;
static ulong	ops[NFaultclass];

/* 0..99, from the seed, the kind of failure and the operation alone */
static ulong
draw(int i, ulong n)
{
	ulong x;

	x = seed*0x9e3779b1UL + i*0x85ebca77UL + n*0xc2b2ae3dUL;
	x ^= x>>16;
	x *= 0x85ebca6bUL;
	x ^= x>>13;
	x *= 0xc2b2ae35UL;
	x ^= x>>16;
	return x%100;
}

/*
 * The drivers ask before each operation, with their lock held: the Fault*
 * to act out, or 0.  With more than one due, the first of the table; the
 * others count the operation as seen.
 */
int
faultop(int class, ulong addr)
{
	Point *p;
	int i, r, s;

	r = 0;
	s = splhi();
	ops[class]++;
	for(i = 1; i < nelem(points); i++){
		p = &points[i];
		if(!p->on || p->class != class || p->addr != 0 && p->addr != addr)
			continue;
		p->seen++;
		if(r != 0 || p->count != 0 && p->failed >= p->count)
			continue;
		if(p->at != 0 ? p->seen < p->at : draw(i, p->seen) >= p->chance)
			continue;
		if(p->failed < NFIRST)
			p->first[p->failed] = p->seen;
		p->failed++;
		r = i;
	}
	splx(s);
	return r;
}

/* sleep.c and the devices it stops, at each step; may raise */
void
faultstep(int step)
{
	char e[40];

	switch(faultop(FaultStep, step)){
	case FaultError:
		snprint(e, sizeof e, "failed on purpose at step %d", step);
		error(e);
	case FaultHold:
		print("faultctl: held at step %d by %lud\n", step, up->pid);
		tsleep(&up->sleep, return0, nil, HOLDMS);
		print("faultctl: step %d goes on\n", step);
	}
}

static void
clearpoint(Point *p)
{
	p->on = 0;
	p->at = p->chance = p->count = p->addr = 0;
	p->seen = p->failed = 0;
}

static ulong
number(char *s, char **e)
{
	ulong v;

	if(*s < '0' || *s > '9')
		error(Ebadctl);
	v = strtoul(s, e, 0);
	return v;
}

static ulong
lastnumber(char *s)
{
	ulong v;
	char *e;

	v = number(s, &e);
	if(*e != 0)
		error(Ebadctl);
	return v;
}

static void
faultctl(char *cmd)
{
	char *f[6], *e;
	ulong n, chance, count, addr;
	Point *p;
	int i, nf, s;

	nf = getfields(cmd, f, nelem(f), 1, " \t\r\n");
	if(nf > 0 && f[nf-1][0] == 0)
		nf--;
	if(nf == 1 && strcmp(f[0], "reset") == 0){
		s = splhi();
		for(i = 1; i < nelem(points); i++)
			clearpoint(&points[i]);
		memset(ops, 0, sizeof ops);
		seed = 1;
		splx(s);
		return;
	}
	if(nf == 2 && strcmp(f[0], "seed") == 0){
		seed = lastnumber(f[1]);
		return;
	}
	if(nf < 3 || nf > 5)
		error(Ebadctl);
	for(i = 1; i < nelem(points); i++)
		if(strcmp(points[i].dev, f[0]) == 0 && strcmp(points[i].name, f[1]) == 0)
			break;
	if(i == nelem(points))
		error(Ebadctl);
	p = &points[i];
	if(nf == 5 && p->class != FaultI2c && p->class != FaultStep)
		error(Ebadctl);
	n = number(f[2], &e);
	chance = 0;
	if(strcmp(e, "%") == 0){
		if(n < 1 || n > 100)
			error(Ebadctl);
		chance = n;
		n = 0;
	}else if(*e != 0)
		error(Ebadctl);
	count = nf > 3 ? lastnumber(f[3]) : chance == 0;
	addr = nf > 4 ? lastnumber(f[4]) : 0;
	s = splhi();
	clearpoint(p);
	if(n != 0 || chance != 0){
		p->at = n;
		p->chance = chance;
		p->count = count;
		p->addr = addr;
		p->on = 1;
	}
	splx(s);
}

static char*
faultstr(char *b, char *e)
{
	Point *p;
	int i, j;

	b = seprint(b, e, "seed %lud\nops i2c=%lud write=%lud erase=%lud read=%lud update=%lud wait=%lud spi=%lud step=%lud chip=%lud\n",
		seed, ops[FaultI2c], ops[FaultProg], ops[FaultErase], ops[FaultRead],
		ops[FaultUpdate], ops[FaultWait], ops[FaultSpi],
		ops[FaultStep], ops[FaultChip]);
	for(i = 1; i < nelem(points); i++){
		p = &points[i];
		if(!p->on)
			continue;
		b = seprint(b, e, "%s %s ", p->dev, p->name);
		if(p->at != 0)
			b = seprint(b, e, "at=%lud", p->at);
		else
			b = seprint(b, e, "chance=%lud%%", p->chance);
		b = seprint(b, e, " count=%lud", p->count);
		if(p->addr != 0)
			b = seprint(b, e, p->class == FaultStep ? " step=%lud" : " addr=0x%.2lux", p->addr);
		b = seprint(b, e, " seen=%lud failed=%lud", p->seen, p->failed);
		for(j = 0; j < p->failed && j < NFIRST; j++)
			b = seprint(b, e, "%s%lud", j == 0 ? " first=" : ",", p->first[j]);
		b = seprint(b, e, "\n");
	}
	return b;
}

static Chan*
faultattach(char *spec)
{
	return devattach('F', spec);
}

static Walkqid*
faultwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, faulttab, nelem(faulttab), devgen);
}

static int
faultstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, faulttab, nelem(faulttab), devgen);
}

static Chan*
faultopen(Chan *c, int omode)
{
	return devopen(c, omode, faulttab, nelem(faulttab), devgen);
}

static void
faultclose(Chan *c)
{
	USED(c);
}

static long
faultread(Chan *c, void *va, long n, vlong off)
{
	enum { Size = 2048 };
	char *b;

	if(c->qid.type & QTDIR)
		return devdirread(c, va, n, faulttab, nelem(faulttab), devgen);
	b = smalloc(Size);
	if(waserror()){
		free(b);
		nexterror();
	}
	faultstr(b, b + Size);
	n = readstr(off, va, n, b);
	poperror();
	free(b);
	return n;
}

static long
faultwrite(Chan *c, void *va, long n, vlong off)
{
	char buf[64];

	USED(off);
	if((ulong)c->qid.path != Qctl)
		error(Ebadusefd);
	if(n >= sizeof buf)
		error(Ebadctl);
	memmove(buf, va, n);
	buf[n] = 0;
	faultctl(buf);
	return n;
}

Dev faultdevtab = {
	'F',
	"fault",

	devreset,
	devinit,
	devshutdown,
	faultattach,
	faultwalk,
	faultstat,
	faultopen,
	devcreate,
	faultclose,
	faultread,
	devbread,
	faultwrite,
	devbwrite,
	devremove,
	devwstat,
};
