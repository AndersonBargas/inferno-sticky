/*
 * Turning the board off.  The supply has its own controller, which the
 * power key and pulses on a pin of the expander reach; nothing says here
 * whether it obeyed, except being still alive.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"
#include "epd.h"

enum {
	Pulses	= 15,				/* a train, as the maker's */
	Pulsems	= 100,
	Trains	= 3,
	Keyms	= 10000,			/* wait for the key to go up */
};

static struct {
	Lock	l;
	int	on;
} going;

static void
offproc(void *a)
{
	int i, b, w;

	USED(a);
	print("power: turning off\n");
	lightget(&b, &w);
	lightset(0, w);
	/* paper keeps its image: a white one says it is off */
	epdhalt();
	/* a key held down hides the pulses */
	for(i = 0; keydown(Kpower) && i < Keyms; i += Pulsems)
		tsleep(&up->sleep, return0, nil, Pulsems);
	for(i = 0; i < Trains*Pulses; i++){
		offpulse(1);
		tsleep(&up->sleep, return0, nil, Pulsems);
		offpulse(0);
		tsleep(&up->sleep, return0, nil, Pulsems);
	}
	print("power: still on\n");
	lightset(b, w);
	used();				/* it may have dozed meanwhile */
	epdresume();
	going.on = 0;
	pexit("", 0);
}

void
poweroff(void)
{
	int was;

	lock(&going.l);
	was = going.on;
	going.on = 1;
	unlock(&going.l);
	if(!was)
		kproc("poweroff", offproc, nil, 0);
}
