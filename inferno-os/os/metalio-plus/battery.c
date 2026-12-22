/*
 * The battery's gauge and the charger.
 *
 * The board comes with one of two gauges, a TI BQ27220 or a CX2271.  Only
 * their voltage and current are used: the charge the BQ27220 computes needs
 * a configuration that it forgets without power, and the CX2271 has none.
 * The percentage is the maker's curve for this cell.
 *
 * Of the charger, a CX25601N, only the current is set, to what the maker's
 * firmware uses.  The voltage to charge to stays as the chip has it.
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
	Samplems	= 5000,
	Nfail		= 3,			/* reads in a row to give up on */
	Idlema		= 5,			/* less than this is no current */
	Emptymv		= 3300,
	Fullmv		= 4300,			/* while charging */
	Cutmv		= 3100,			/* off, to save the cell */

	/* BQ27220, little endian */
	Bvolt		= 0x08,			/* mV */
	Bcur		= 0x0C,			/* mA, positive into the cell */

	/* CX2271, big endian */
	Xid		= 0x00,
	Xvolt		= 0x02,			/* 14 bits of 0.73242 mV */
	Xmode		= 0x08,
	Xstate		= 0x09,
	  Xshutdown	= 0x02,
	  Xactive	= 0x08,
	  Xsleep	= 0x10,			/* it measures in this one too */
	Xcur		= 0x0E,			/* 3.662 uV over the sense resistor */
	Xsense		= 10,			/* mOhm */

	/* CX25601N */
	Cichg		= 0x02,			/* 80 mA from bit 6, 6 bits */
	Ciin		= 0x06,			/* 20 mA from bit 4, 8 bits */
	Cctl		= 0x16,
	  Cwatchdog	= 3<<0,
	Cstatus		= 0x1E,			/* 4:3 charging, 2:0 input */
	Chargema	= 960,
};

/* while it discharges, by tenths of the charge */
static ushort curve[] = {
	3300, 3481, 3565, 3624, 3663, 3702, 3757, 3828, 3919, 4021, 4211,
};

static struct {
	Lock	l;
	int	ok;
	int	mv;
	int	ma;
	int	pct10;				/* tenths of 1%, smoothed */
	char	*status;
} batt;

static int	gauge;				/* its address, 0: none */
static int	charger;			/* it answered and was set up */
static int	cable = 1;

static int
wr1(int addr, int reg, int v)
{
	uchar b;

	b = v;
	return i2cwr(addr, reg, &b, 1);
}

static int
rd1(int addr, int reg)
{
	uchar b;

	if(i2crd(addr, reg, &b, 1) < 0)
		return -1;
	return b;
}

static int
setbits(int reg, int mask, int v)
{
	int o;

	o = rd1(BOARD_CHARGER_ADDR, reg);
	if(o < 0)
		return -1;
	return wr1(BOARD_CHARGER_ADDR, reg, o & ~mask | v);
}

/* the watchdog first, or the chip takes its own values back */
static int
chargerinit(void)
{
	int c, i;

	c = Chargema/80;
	i = Chargema/20;
	if(setbits(Cctl, Cwatchdog, 0) < 0
	|| setbits(Cichg, 3<<6, (c & 3)<<6) < 0
	|| setbits(Cichg+1, 0xF, c>>2) < 0
	|| setbits(Ciin, 0xF<<4, (i & 0xF)<<4) < 0
	|| setbits(Ciin+1, 0xF, i>>4) < 0)
		return -1;
	return 0;
}

static int
cx2271init(void)
{
	int s;

	if(rd1(BOARD_CX2271_ADDR, Xid) != 1)
		return -1;
	s = rd1(BOARD_CX2271_ADDR, Xstate);
	if(s == Xshutdown){
		if(wr1(BOARD_CX2271_ADDR, 0x90, 0x00) < 0
		|| wr1(BOARD_CX2271_ADDR, 0x91, 0x55) < 0
		|| wr1(BOARD_CX2271_ADDR, Xmode, 0x26) < 0
		|| wr1(BOARD_CX2271_ADDR, Xmode, 0x06) < 0)
			return -1;
		tsleep(&up->sleep, return0, nil, 500);
		s = rd1(BOARD_CX2271_ADDR, Xstate);
	}
	return s == Xactive || s == Xsleep ? 0 : -1;
}

static int
findgauge(void)
{
	if(i2cprobe(BOARD_BQ27220_ADDR) == 0)
		return BOARD_BQ27220_ADDR;
	if(i2cprobe(BOARD_CX2271_ADDR) == 0 && cx2271init() == 0)
		return BOARD_CX2271_ADDR;
	return 0;
}

static int
measure(int *mv, int *ma)
{
	uchar v[2], c[2];

	if(gauge == BOARD_BQ27220_ADDR){
		if(i2crd(gauge, Bvolt, v, 2) < 0 || i2crd(gauge, Bcur, c, 2) < 0)
			return -1;
		*mv = v[1]<<8 | v[0];
		*ma = (short)(c[1]<<8 | c[0]);
	}else{
		if(i2crd(gauge, Xvolt, v, 2) < 0 || i2crd(gauge, Xcur, c, 2) < 0)
			return -1;
		*mv = ((v[0]<<8 | v[1]) & 0x3FFF)*7324/10000;
		*ma = (short)(c[0]<<8 | c[1])*3662/(Xsense*1000);
	}
	return *mv < 2500 || *mv > 5000 ? -1 : 0;
}

static int
percent10(int mv, int charging)
{
	int i;

	if(mv <= Emptymv)
		return 0;
	if(charging)
		return mv >= Fullmv ? 1000 : (mv-Emptymv)*1000/(Fullmv-Emptymv);
	for(i = 1; i < nelem(curve); i++)
		if(mv <= curve[i])
			return (i-1)*100 + (mv-curve[i-1])*100/(curve[i]-curve[i-1]);
	return 1000;
}

static void
batproc(void *a)
{
	int mv, ma, st, p, charging, was, nfail, nlow;

	USED(a);
	was = -1;
	nfail = nlow = 0;
	for(;; tsleep(&up->sleep, return0, nil, Samplems)){
		st = rd1(BOARD_CHARGER_ADDR, Cstatus);
		cable = st < 0 || (st & 7) != 0;
		if(st < 0)
			charger = 0;
		else if(!charger && chargerinit() == 0){
			charger = 1;
			print("battery: charger, %d mA\n", Chargema);
		}
		if(gauge == 0){
			gauge = findgauge();
			if(gauge == 0)
				continue;
			print("battery: %s\n", gauge == BOARD_BQ27220_ADDR ? "BQ27220" : "CX2271");
			nfail = 0;
			was = -1;
		}
		if(measure(&mv, &ma) < 0){
			if(++nfail >= Nfail){
				print("battery: the gauge stopped answering\n");
				gauge = 0;
				batt.ok = 0;
			}
			continue;
		}
		nfail = 0;
		charging = ma > Idlema;
		p = percent10(mv, charging);
		lock(&batt.l);
		/* the two curves differ: start again on the other */
		batt.pct10 = charging == was ? (batt.pct10*7 + p)/8 : p;
		batt.mv = mv;
		batt.ma = ma;
		if(charging)
			batt.status = "charging";
		else if(ma < -Idlema)
			batt.status = "discharging";
		else if(st >= 0 && (st & 7) != 0 && mv >= Fullmv-100)
			batt.status = "full";
		else
			batt.status = "idle";
		batt.ok = 1;
		unlock(&batt.l);
		was = charging;

		/* only without a cable, and only if the charger can say so */
		if(mv <= Cutmv && !charging && !cable){
			if(++nlow == Nfail){
				print("battery: %d mV: turning off\n", mv);
				poweroff();
			}
		}else
			nlow = 0;
	}
}

/* as the Sticky's /dev/battery; -1 without a gauge */
int
batteryfmt(char *s, int n)
{
	int mv, ma, p;
	char *st;

	lock(&batt.l);
	mv = batt.mv;
	ma = batt.ma;
	p = batt.pct10;
	st = batt.status;
	unlock(&batt.l);
	if(!batt.ok)
		return -1;
	snprint(s, n, "voltage=%dmV percent=%d%% current=%dmA status=%s\n",
		mv, (p+5)/10, ma, st);
	return 0;
}

int
oncable(void)
{
	return cable;
}

void
batteryinit(void)
{
	kproc("battery", batproc, nil, 0);
}
