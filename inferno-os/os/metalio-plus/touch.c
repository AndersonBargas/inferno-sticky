/*
 * The touch controller, an FT6336U on the board's I2C bus.
 *
 * Its INT pin stays low while a finger is down.  The process below looks
 * at the pin every tick and reads the point while it is low, and every
 * Idlems all the same, should the pin fail.
 *
 * The three keys printed under the panel (home, back, next) are touches
 * too, at y = 1600, off the panel.  A touch belongs to where it began: one
 * that began on a key never moves the pointer, nor the reverse.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "board.h"
#include "epd.h"

enum {
	/* registers */
	Rstatus		= 0x02,		/* points; then XH XL YH YL of the first */
	Rid2		= 0x9F,
	  Id2		= 0x26,
	Rid		= 0xA3,
	  Id		= 0x64,
	Rintmode	= 0xA4,		/* 0: low for as long as there is a touch */

	/* event, in the top bits of XH */
	Edown		= 0,
	Econtact	= 2,

	Tickms		= 10,
	Idlems		= 200,
	Maxerr		= 5,		/* reads lost before the finger counts as up */

	Keyy		= 1600,
	Keyx		= 100,		/* home; back and next at 200 and 300 */
	Keytol		= 30,
};

/* 1 and the point, as the chip has it; 0 if there is none; -1 if the read failed */
static int
touchread(int *x, int *y)
{
	uchar b[5];
	int n, ev;

	if(i2crd(BOARD_TOUCH_ADDR, Rstatus, b, sizeof b) < 0)
		return -1;
	n = b[0] & 0xF;
	if(n > 2)
		return -1;		/* it only knows two */
	ev = b[1]>>6;
	if(n == 0 || ev != Edown && ev != Econtact)
		return 0;
	*x = (b[1]&0xF)<<8 | b[2];
	*y = (b[3]&0xF)<<8 | b[4];
	return 1;
}

/* the point to the screen; -1 off the panel */
static int
toscreen(int tx, int ty, int *x, int *y)
{
	/* upright: x along the panel's rows of gates, y along its lines */
	if(tx >= Ph || ty >= Pw)
		return -1;
#if BOARD_PORTRAIT
	*x = tx/BOARD_SCALE;
	*y = ty/BOARD_SCALE;
#else
	*x = ty/BOARD_SCALE;
	*y = (Ph-1-tx)/BOARD_SCALE;
#endif
	return 0;
}

/* the key printed at a point, or -1 */
static int
tokey(int tx, int ty)
{
	int i;

	if(abs(ty - Keyy) <= Keytol)
		for(i = 0; i < 3; i++)
			if(abs(tx - Keyx*(i+1)) <= Keytol)
				return Khome+i;
	return -1;
}

/* reset and check the chip */
static char*
setup(void)
{
	uchar id, id2, mode;

	gpioin(BOARD_TOUCH_INT);
	if(touchreset() < 0)
		return "no reset";
	if(i2crd(BOARD_TOUCH_ADDR, Rid, &id, 1) < 0
	|| i2crd(BOARD_TOUCH_ADDR, Rid2, &id2, 1) < 0)
		return "no answer";
	if(id != Id || id2 != Id2)
		return "not an FT6336U";
	mode = 0;
	if(i2cwr(BOARD_TOUCH_ADDR, Rintmode, &mode, 1) < 0)
		return "setup failed";
	return nil;
}

static void
touchproc(void *a)
{
	char *e;
	int r, tx, ty, x, y, down, key, nerr, idle;

	USED(a);
	e = setup();
	if(e != nil){
		print("touch: %s: it stays off\n", e);
		pexit("", 0);
	}
	print("touch: FT6336U\n");
	x = y = 0;
	down = 0;
	key = -1;
	nerr = 0;
	idle = 0;
	for(;;){
		tsleep(&up->sleep, return0, nil, Tickms);
		if(!down && gpioget(BOARD_TOUCH_INT)){
			idle += Tickms;
			if(idle < Idlems)
				continue;
		}
		idle = 0;
		r = touchread(&tx, &ty);
		if(r < 0){
			if(++nerr == Maxerr)
				print("touch: no answer\n");
			if(nerr < Maxerr)
				continue;
			r = 0;
		}else{
			if(nerr >= Maxerr)
				print("touch: back\n");
			nerr = 0;
		}
		if(r)
			used();
		if(r && !down){
			key = tokey(tx, ty);
			if(key >= 0)
				keyset(key, 1);
		}
		if(key >= 0){
			if(!r){
				keyset(key, 0);
				key = -1;
			}
		}else if(r && toscreen(tx, ty, &x, &y) == 0)
			mousetrack(1, x, y, 0);
		else if(!r && down)
			mousetrack(0, x, y, 0);
		down = r;
	}
}

void
touchinit(void)
{
	kproc("touch", touchproc, nil, 0);
}
