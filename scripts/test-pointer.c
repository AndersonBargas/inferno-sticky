/*
 * The queue of os/port/devpointer.c on the host; see test-pointer.sh.
 * have() tells whether a read would return now or wait for another event.
 */
#include <stdio.h>
#include <stdlib.h>

#define ulong	unsigned int
#define nil	((void*)0)
#define QTDIR	0x80
#define TK2MS(t)	((t)*10)
#define MACHP(n)	(&mach)

typedef struct { int x; } Rendez, Ref, QLock;
typedef struct { int x, y; } Point;
typedef struct { char *name; struct { int path, vers, type; } qid; int length, perm; } Dirtab;

static struct { ulong ticks; } mach;

static void	wakeup(Rendez *r) { }
static void	drawactive(int on) { }
static Point	Pt(int x, int y) { Point p = { x, y }; return p; }

static void
sleep(Rendez *r, int (*cond)(void*), void *a)
{
	if(!cond(a)){
		printf("test-pointer: FAIL a read with nothing to read\n");
		exit(1);
	}
}

#include "pointer-host.c"

static int bad;
static char *name;

static int
have(void)
{
	return ptrqnotempty(nil);
}

static void
move(int b, int x)
{
	mach.ticks += 50;		/* never a double click */
	mousetrack(b, x, 100, 0);
}

/* the next read gives this, now */
static void
want(int b, int x)
{
	Pointer e;

	if(!have()){
		printf("test-pointer: FAIL %s: %s at %d waits for another event\n",
			name, b ? "press" : "release", x);
		bad = 1;
		return;
	}
	e = mouseconsume();
	if(e.b != b || e.x != x){
		printf("test-pointer: FAIL %s: read %d at %d, not %d at %d\n",
			name, e.b, e.x, b, x);
		bad = 1;
	}
}

static void
wantnone(void)
{
	if(have()){
		printf("test-pointer: FAIL %s: an event too many\n", name);
		bad = 1;
	}
}

static void
start(char *s)
{
	name = s;
	while(have())
		mouseconsume();
}

int
main(void)
{
	int i, n;
	Pointer e;

	start("read in time");
	move(1, 10); want(1, 10); wantnone();
	move(0, 10); want(0, 10); wantnone();

	start("a tap read late");
	move(1, 20); move(0, 20);
	want(1, 20); want(0, 20); wantnone();

	start("the taps after it");
	for(i = 30; i < 60; i += 10){
		move(1, i); want(1, i);
		move(0, i); want(0, i);
		wantnone();
	}

	start("three taps read late");
	for(i = 60; i < 90; i += 10){
		move(1, i); move(0, i);
	}
	for(i = 60; i < 90; i += 10){
		want(1, i); want(0, i);
	}
	wantnone();

	start("a drag read late");
	move(1, 100); move(1, 110); move(1, 120);
	want(1, 100); want(1, 120); wantnone();
	move(0, 120); want(0, 120); wantnone();

	/* the presses that do not fit are lost; the finger is not left down */
	start("a full queue");
	for(i = 0; i < 20; i++){
		move(1, 200+i); move(0, 200+i);
	}
	for(i = 0; i < Nevent/2; i++){
		want(1, 200+i); want(0, 200+i);
	}
	want(0, 219); wantnone();

	start("a full queue that ends with a press");
	for(i = 0; i < 20; i++){
		move(1, 300+i); move(0, 300+i);
	}
	move(1, 330);
	for(n = 0; have(); n++)
		e = mouseconsume();
	if(n != Nevent+1 || e.b != 1 || e.x != 330){
		printf("test-pointer: FAIL %s: %d events, the last %d at %d\n", name, n, e.b, e.x);
		bad = 1;
	}

	if(!bad)
		printf("test-pointer: all ok\n");
	return bad;
}
