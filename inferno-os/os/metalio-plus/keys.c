/*
 * The keys, and #B, the board's device:
 *
 *	/dev/buttons	a line an event, `name down', `name long' (held 700 ms)
 *			or `name up'; a read waits for one
 *	/dev/light	the front light: brightness and warmth, 0 to 100; a
 *			write may leave out the second
 *	/dev/battery	voltage, charge, current and what it is doing
 *	/dev/poweroff	`now' turns the board off
 *	/dev/idle	seconds without use to doze and to turn off, 0 for
 *			never; and whether it dozes, and the CPU's clock
 *	/dev/modem	the 4G modem (modem.c)
 *
 * Volume and power are on the expander, active low, and its INT pin is low
 * while an input has changed since it was read.  Home, back and next are
 * touches off the panel (touch.c).
 *
 * While nobody reads /dev/buttons, back and next type Pgup and Pgdown and
 * holding home turns the light on or off.  Holding power always turns the
 * board off.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include <keyboard.h>
#include "io.h"
#include "board.h"
#include "epd.h"

enum {
	Tickms		= 20,			/* also the debounce: two equal reads */
	Pollms		= 1000,			/* should INT fail */
	Longms		= 700,
	Offms		= 3000,

	Qdir		= 0,
	Qbuttons,
	Qlight,
	Qbattery,
	Qoff,
	Qidle,
	Qmodem,
};

typedef struct Key Key;
struct Key
{
	char	*name;
	int	bit;				/* of the expander's port 1 */
	int	raw;				/* the last read: 1 is down */
	int	down;
	int	islong;
	ulong	since;				/* ms */
};

static Key keys[Nkey] = {
[Khome]		{"home"},
[Kback]		{"back"},
[Knext]		{"next"},
[Kvolup]	{"volup", XVOLUP},
[Kvoldown]	{"voldown", XVOLDOWN},
[Kpower]	{"power", XPOWER},
};

static struct {
	Lock	l;
	QLock	rd;				/* one reader waits at a time */
	Rendez	r;
	int	nopen;
	struct {
		uchar	key;
		uchar	what;
	} q[32];
	ulong	ri, wi;
} ev;

static char *whats[] = {"down", "long", "up"};
enum { Wdown, Wlong, Wup };

static Dirtab plustab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"buttons",	{Qbuttons},		0,	0444,
	"light",	{Qlight},		0,	0666,
	"battery",	{Qbattery},		0,	0444,
	"poweroff",	{Qoff},			0,	0222,
	"idle",		{Qidle},		0,	0666,
	"modem",	{Qmodem},		0,	0660,
};

static void
event(int k, int what)
{
	int typed;

	lock(&ev.l);
	typed = ev.nopen == 0;
	if(!typed){
		if(ev.wi - ev.ri == nelem(ev.q))
			ev.ri++;		/* the oldest goes */
		ev.q[ev.wi%nelem(ev.q)].key = k;
		ev.q[ev.wi%nelem(ev.q)].what = what;
		ev.wi++;
	}
	unlock(&ev.l);
	if(!typed){
		wakeup(&ev.r);
		return;
	}
	if(k == Kback && what == Wdown)
		kbdputc(kbdq, Pgup);
	if(k == Knext && what == Wdown)
		kbdputc(kbdq, Pgdown);
	if(k == Khome && what == Wlong)
		lighttoggle();
}

/* a key went down or up; from one process for each key */
void
keyset(int k, int down)
{
	Key *p;

	p = &keys[k];
	if(p->down == down)
		return;
	used();
	p->since = TK2MS(MACHP(0)->ticks);
	p->islong = 0;
	p->down = down;
	event(k, down ? Wdown : Wup);
}

int
keydown(int k)
{
	return keys[k].down;
}

static void
keyproc(void *a)
{
	Key *p;
	uchar in[2];
	int i, v, idle, busy, armed;

	USED(a);
	idle = Pollms;
	busy = 0;
	armed = 0;			/* not by the press that turned it on */
	for(;;){
		tsleep(&up->sleep, return0, nil, Tickms);
		idle += Tickms;
		if(busy || gpioget(BOARD_XINT) == 0 || idle >= Pollms){
			idle = 0;
			busy = 0;
			/* both ports, or INT stays low */
			if(xread(in) == 0)
				for(i = 0; i < Nkey; i++){
					p = &keys[i];
					if(p->bit == 0)
						continue;
					v = (in[1] & p->bit) == 0;
					if(v == p->raw)
						keyset(i, v);
					p->raw = v;
					if(i == Kpower && !v && !p->down)
						armed = 1;
					busy |= v;
					busy |= v != p->down;
				}
		}
		for(i = 0; i < Nkey; i++){
			p = &keys[i];
			if(p->down && !p->islong && TK2MS(MACHP(0)->ticks) - p->since >= Longms){
				p->islong = 1;
				event(i, Wlong);
			}
		}
		p = &keys[Kpower];
		if(armed && p->down && TK2MS(MACHP(0)->ticks) - p->since >= Offms){
			armed = 0;
			poweroff();
		}
	}
}

void
keysinit(void)
{
	gpioin(BOARD_XINT);
	kproc("keys", keyproc, nil, 0);
}

static Chan*
plusattach(char *spec)
{
	return devattach('B', spec);
}

static Walkqid*
pluswalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, plustab, nelem(plustab), devgen);
}

static int
plusstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, plustab, nelem(plustab), devgen);
}

static Chan*
plusopen(Chan *c, int omode)
{
	c = devopen(c, omode, plustab, nelem(plustab), devgen);
	if((ulong)c->qid.path == Qbuttons){
		lock(&ev.l);
		if(ev.nopen++ == 0)
			ev.ri = ev.wi;
		unlock(&ev.l);
	}
	return c;
}

static void
plusclose(Chan *c)
{
	if((c->flag & COPEN) && (ulong)c->qid.path == Qbuttons){
		lock(&ev.l);
		ev.nopen--;
		unlock(&ev.l);
	}
}

static int
pending(void *a)
{
	USED(a);
	return ev.ri != ev.wi;
}

static long
plusread(Chan *c, void *a, long n, vlong off)
{
	char s[80];
	int b, w, k, what;

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, plustab, nelem(plustab), devgen);
	case Qlight:
		lightget(&b, &w);
		snprint(s, sizeof s, "%d %d\n", b, w);
		return readstr(off, a, n, s);
	case Qidle:
		idlefmt(s, sizeof s);
		return readstr(off, a, n, s);
	case Qmodem:
		return modemread(a, n, off);
	case Qbattery:
		if(batteryfmt(s, sizeof s) < 0)
			error("no battery gauge");
		return readstr(off, a, n, s);
	case Qbuttons:
		if(n < 16)
			error(Etoosmall);
		qlock(&ev.rd);
		if(waserror()){
			qunlock(&ev.rd);
			nexterror();
		}
		sleep(&ev.r, pending, nil);
		lock(&ev.l);
		k = ev.q[ev.ri%nelem(ev.q)].key;
		what = ev.q[ev.ri%nelem(ev.q)].what;
		ev.ri++;
		unlock(&ev.l);
		poperror();
		qunlock(&ev.rd);
		return snprint(a, n, "%s %s\n", keys[k].name, whats[what]);
	}
	error(Egreg);
	return 0;
}

static long
pluswrite(Chan *c, void *a, long n, vlong off)
{
	char s[140], *f[3];
	int nf, i, v[2], isidle;

	USED(off);
	isidle = (ulong)c->qid.path == Qidle;
	switch((ulong)c->qid.path){
	case Qlight:
	case Qoff:
	case Qidle:
	case Qmodem:
		break;
	default:
		error(Eperm);
	}
	if(n >= sizeof s)
		error(Ebadarg);
	memmove(s, a, n);
	s[n] = 0;
	if((ulong)c->qid.path == Qmodem){
		modemctl(s);
		return n;
	}
	nf = tokenize(s, f, nelem(f));
	if((ulong)c->qid.path == Qoff){
		if(nf != 1 || strcmp(f[0], "now") != 0)
			error(Ebadarg);
		poweroff();
		return n;
	}
	if(nf < 1 || nf > 2 || isidle && nf != 2)
		error(Ebadarg);
	lightget(&v[0], &v[1]);
	for(i = 0; i < nf; i++){
		v[i] = atoi(f[i]);
		if(f[i][0] < '0' || f[i][0] > '9' || v[i] > (isidle ? 7*24*3600 : 100))
			error(Ebadarg);
	}
	if(isidle)
		idleset(v[0], v[1]);
	else
		lightset(v[0], v[1]);
	return n;
}

Dev plusdevtab = {
	'B',
	"plus",

	devreset,
	devinit,
	devshutdown,
	plusattach,
	pluswalk,
	plusstat,
	plusopen,
	devcreate,
	plusclose,
	plusread,
	devbread,
	pluswrite,
	devbwrite,
	devremove,
	devwstat,
};
