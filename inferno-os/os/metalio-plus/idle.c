/*
 * What to do when nobody uses the board: after `doze' seconds the light
 * goes out and the CPU slows down, which nobody sees, as paper keeps its
 * image; after `off' seconds, without a cable, the board turns off.
 *
 * A touch or a key is use, and so is a program that keeps the CPU busy.
 * This is not the chip's light sleep: its clocks and memories stay on.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "epd.h"

enum {
	Checkms		= 1000,
	Busypc		= 50,			/* CPU load that counts as use */
};

static struct {
	QLock	l;				/* doze and wake */
	int	dozes;				/* s; 0: never */
	int	offs;
	ulong	last;				/* when it was used, ms */
	int	dozing;
	int	bright, warm;			/* the light before */
	int	panel;				/* the panel is being driven */
} idle = {
	.dozes = 5*60,
	.offs = 30*60,
};

static uvlong
idleus(void)
{
	uvlong t;
	int s;

	s = splhi();
	t = cpuidleus;
	splx(s);
	return t;
}

static ulong
nowms(void)
{
	return TK2MS(MACHP(0)->ticks);
}

/* the scan's memory traffic wants the usual clocks */
static void
setcpu(void)
{
	int s;

	s = splhi();
	cpuslow(idle.dozing && !idle.panel);
	splx(s);
}

void
idlepanel(int on)
{
	idle.panel = on;
	setcpu();
}

static void
doze(void)
{
	qlock(&idle.l);
	if(!idle.dozing){
		lightget(&idle.bright, &idle.warm);
		lightset(0, idle.warm);
		idle.dozing = 1;
		setcpu();
		print("idle: dozing at %d MHz\n", cpumhz());
	}
	qunlock(&idle.l);
}

/* somebody is there; from a process */
void
used(void)
{
	int b, w;

	idle.last = nowms();
	if(!idle.dozing)
		return;
	qlock(&idle.l);
	if(idle.dozing){
		idle.dozing = 0;
		setcpu();
		lightget(&b, &w);
		if(b == 0)
			lightset(idle.bright, idle.warm);
		print("idle: awake at %d MHz\n", cpumhz());
	}
	qunlock(&idle.l);
}

static void
idleproc(void *a)
{
	uvlong t, t0, c, c0;
	ulong s;

	USED(a);
	t0 = machus();
	c0 = idleus();
	for(;;){
		tsleep(&up->sleep, return0, nil, Checkms);
		t = machus();
		c = idleus();
		if((t-t0) - (c-c0) > (t-t0)*Busypc/100)
			used();
		t0 = t;
		c0 = c;
		s = (nowms() - idle.last)/1000;
		if(idle.dozes > 0 && s >= idle.dozes)
			doze();
		if(idle.offs > 0 && s >= idle.offs && !oncable()){
			print("idle: %lud s without use: turning off\n", s);
			idle.last = nowms();
			poweroff();
		}
	}
}

void
idleset(int dozes, int offs)
{
	idle.dozes = dozes;
	idle.offs = offs;
	used();
}

void
idlefmt(char *s, int n)
{
	snprint(s, n, "%d %d %s %dMHz\n", idle.dozes, idle.offs,
		idle.dozing ? "dozing" : "awake", cpumhz());
}

void
idleinit(void)
{
	idle.last = nowms();
	kproc("idle", idleproc, nil, 0);
}
