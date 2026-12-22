/*
 * Metalio E-Ink4 Plus: the I/O expander and the supplies of the panel.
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
	/* TCA9555, port 0; port 1 is the next register */
	Xin	= 0,
	Xout	= 2,
	Xconf	= 6,			/* 1 = input */

	/* TPS65185 */
	Tenable	= 0x01,
	Tvcom1	= 0x03,
	Tvcom2	= 0x04,
	Tint1	= 0x07,
	Tint2	= 0x08,
	Tupseq0	= 0x09,
	Tupseq1	= 0x0A,
	Tpg	= 0x0F,
	  Pgall	= 0xFA,			/* every rail in regulation */
	Trevid	= 0x10,
};

static int	xaddr;			/* 0: no expander */
static uchar	xport0;			/* what port 0 drives */

static int
xwrite(int reg, int v)
{
	uchar b;

	b = v;
	return i2cwr(xaddr, reg, &b, 1);
}

static int
tpswrite(int reg, int v)
{
	uchar b;

	b = v;
	return i2cwr(BOARD_TPS_ADDR, reg, &b, 1);
}

static int
tpsread(int reg)
{
	uchar b;

	if(i2crd(BOARD_TPS_ADDR, reg, &b, 1) < 0)
		return -1;
	return b;
}

static int
xinit9555(void)
{
	int a;

	for(a = 0x20; a < 0x28; a++)
		if(i2cprobe(a) == 0)
			break;
	if(a == 0x28)
		return -1;
	xaddr = a;
	xport0 = XSCREEN;
	/* levels before directions, so nothing blinks */
	if(xwrite(Xout, xport0) < 0
	|| xwrite(Xconf, ~(XVCOM|XPWRUP|XWAKEUP|XMOTOR|XAMP|XSCREEN)) < 0
	|| xwrite(Xout+1, XTOUCHRST|XRAIL) < 0
	|| xwrite(Xconf+1, ~(XTOUCHRST|XOFFPULSE|XRAIL)) < 0){
		xaddr = 0;
		return -1;
	}
	return 0;
}

static int
xset(int on, int off)
{
	xport0 = xport0 & ~off | on;
	return xwrite(Xout, xport0);
}

int
xread(uchar *p)
{
	if(xaddr == 0)
		return -1;
	return i2crd(xaddr, Xin, p, 2);
}

void
offpulse(int on)
{
	if(xaddr != 0)
		xwrite(Xout+1, XTOUCHRST|XRAIL|(on ? XOFFPULSE : 0));
}

static char*
poweron(void)
{
	uchar b;
	int i;

	/* PWRUP low and WAKEUP high: standby, registers alive */
	if(xset(XWAKEUP, XPWRUP|XVCOM) < 0)
		return "expander";
	tsleep(&up->sleep, return0, nil, 50);
	if(tpsread(Trevid) < 0)
		return "the TPS65185 does not answer";
	/* order and delays in which the rails come up */
	if(tpswrite(Tupseq0, 0xE4) < 0 || tpswrite(Tupseq1, 0x55) < 0)
		return "TPS65185 sequence";
	if(xset(XPWRUP|XVCOM, 0) < 0)
		return "expander";
	for(i = 0;; i++){
		if(i2crd(xaddr, Xin, &b, 1) == 0 && b & XPWRGOOD)
			break;
		if(i == 25)
			return "no PWR_GOOD";
		tsleep(&up->sleep, return0, nil, 10);
	}
	/* VCOM in steps of 10 mV, 9 bits */
	if(tpswrite(Tenable, 0x3F) < 0
	|| tpswrite(Tvcom2, BOARD_EPD_VCOM/10>>8) < 0
	|| tpswrite(Tvcom1, BOARD_EPD_VCOM/10) < 0)
		return "TPS65185 VCOM";
	for(i = 0; (tpsread(Tpg) & Pgall) != Pgall; i++){
		if(i == 20)
			return "rails not in regulation";
		tsleep(&up->sleep, return0, nil, 10);
	}
	return nil;
}

int
epdpoweron(void)
{
	char *e;

	if(xaddr == 0)
		return -1;
	e = poweron();
	if(e == nil)
		return 0;
	print("epd: power: %s (int1 %#x int2 %#x pg %#x)\n", e,
		tpsread(Tint1), tpsread(Tint2), tpsread(Tpg));
	epdpoweroff();
	return -1;
}

/* the caller has already disabled the panel's outputs */
void
epdpoweroff(void)
{
	xset(0, XPWRUP|XVCOM);
	tsleep(&up->sleep, return0, nil, 10);
	xset(0, XWAKEUP);
}

/*
 * The line also resets the 4G modem and the camera: only for the start,
 * before either is in use (modem.c looks long enough
 * for a modem that starts again).
 */
int
touchreset(void)
{
	if(xaddr == 0 || xwrite(Xout+1, XRAIL) < 0)
		return -1;
	tsleep(&up->sleep, return0, nil, 10);
	if(xwrite(Xout+1, XTOUCHRST|XRAIL) < 0)
		return -1;
	tsleep(&up->sleep, return0, nil, 300);
	return 0;
}

/* from the first process, before the first Dis module */
void
boardinit(void)
{
	i2cinit(BOARD_I2C_SDA, BOARD_I2C_SCL);
	tsleep(&up->sleep, return0, nil, 10);	/* the bus rises */
	if(xinit9555() < 0)
		print("board: no I/O expander: the panel stays off\n");
	else
		print("board: I/O expander at %#x\n", xaddr);
	epdinit();
	lightinit();
	touchinit();
	keysinit();
	batteryinit();
	idleinit();
	modeminit();
}
