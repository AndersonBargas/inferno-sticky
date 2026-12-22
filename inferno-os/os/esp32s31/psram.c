/*
 * ESP32-S31: the octal DDR PSRAM in the package (AP Memory protocol),
 * at 200 MHz, mapped at PSRAMBASE.
 *
 * The sequence is that of ESP-IDF: esp_psram_impl_ap_oct.c, the DQS tuning
 * of esp_mspi and the register layouts of soc/esp32s31.  The controller is
 * MSPI2, which serves the cache; MSPI3 shares its pins and sends single
 * commands, through the routines of the mask ROM.
 *
 * Runs before there is a console or an allocator: it says what happened
 * through psramstatus.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#define	REG32(a)	(*(volatile ulong*)(a))

#define	MSPI2(o)	REG32(0x20502000+(o))
#define	MSPI3(o)	REG32(0x20503000+(o))
/* PSRAM pads: D0-D7, DQS, CK, CS, one register each */
#define	PAD(n)		REG32(0x2058401C+4*(n))
#define	PSRAMCLK	REG32(0x20587068)
#define	PLLCAL		REG32(0x20587174)
#define	ALIVECLK	REG32(0x20589000)
#define	MPLLDIV		REG32(0x20701054)
#define	PMUACTIVECK	REG32(0x2070401C)
#define	PMUIMMCK	REG32(0x207040F4)
#define	PMUPSRAM	REG32(0x207041E8)
#define	PMULDO		REG32(0x20704218)
#define	EFUSELDO	REG32(0x20715078)
/* the bus to the registers of the analog blocks */
#define	MODEMCLK	REG32(0x2010F018)
#define	ANABASE		0x2010F800
#define	ANACTL(n)	REG32(ANABASE+4*(n))
#define	ANACONF1	REG32(ANABASE+0x1C)
#define	ANACONF2	REG32(ANABASE+0x20)
#define	DCACHECTL	REG32(0x2C000004)

enum {
	Ctrlr	= 2,			/* what the ROM calls them */
	Cmdr	= 3,
	Opidtr	= 7,			/* ROM read mode: 8 lines, both edges */
	Cs1	= 1<<1,

	Syncread	= 0x0000,	/* commands of the chip */
	Syncwrite	= 0x8080,
	Regread		= 0x4040,
	Regwrite	= 0xC0C0,
	/* dummy half cycles at 200 MHz */
	Rddummy		= 2*(14-1),
	Wrdummy		= 2*(7-1),
	Regdummy	= 2*(7-1),

	/* PAD */
	Npad	= 11,
	Dqs	= 8,
	Dqson	= 1<<0,

	Mpll	= 0xB,			/* analog block */
	Mpllsel	= 1<<12,
	Anabusy	= 1<<25,
	Anawr	= 1<<24,

	Mmuvalid	= 1<<11,
	Mmupsram	= 1<<10,
	Nmmu		= 1024,
	Psrampg		= 0x10000,

	Testaddr	= 0x80,
	Ntest		= 128,		/* bytes */
	Fifo		= 64,
	Ndelay		= 31,
	Ntries		= 100,
	Waitus		= 10000,
};

/* esp_rom_spi_cmd_t */
typedef struct Romcmd Romcmd;
struct Romcmd
{
	ushort	cmd;
	ushort	cmdbits;
	ulong	*addr;
	ulong	addrbits;
	ulong	*tx;
	ulong	txbits;
	ulong	*rx;
	ulong	rxbits;
	ulong	dummybits;
};

extern	void	romspimode(int, int);	/* linker.ld */
extern	void	romspiconfig(int, Romcmd*);
extern	void	romspistart(int, uchar*, ushort, uchar, int);

char	*psramstatus = "not tried";

/* IDF's pattern: every line toggles against its neighbours */
static const ulong pattern[Ntest/4] = {
	0x7f786655, 0xa5ff005a, 0x3f3c33aa, 0xa5ff5a00,
	0x1f1e9955, 0xa5005aff, 0x0f0fccaa, 0xa55a00ff,
	0x07876655, 0xffa55a00, 0x03c333aa, 0xff00a55a,
	0x01e19955, 0xff005aa5, 0x00f0ccaa, 0xff5a00a5,
	0x80786655, 0x00a5ff5a, 0xc03c33aa, 0x00a55aff,
	0xe01e9355, 0x00ff5aa5, 0xf00fccaa, 0x005affa5,
	0xf8876655, 0x5aa5ff00, 0xfcc333aa, 0x5affa500,
	0xfee19955, 0x5a00a5ff, 0x11f0ccaa, 0x5a00ffa5,
};

static void
delayus(ulong us)
{
	uvlong t;

	for(t = machus(); machus() - t < us;)
		;
}

/* change the bits of mask in *r */
static void
field(volatile ulong *r, ulong mask, ulong v)
{
	*r = (*r & ~mask) | v;
}

/* 1.8 V for the chip, from the regulator inside the S31 */
static void
poweron(void)
{
	ulong e, dref, mul;

	dref = 6;			/* 0.8 V * 9/4 */
	mul = 5;
	e = EFUSELDO;			/* factory calibration, if any */
	if((e>>10 & 0xf) != 0 && (e>>14 & 7) != 0){
		dref = e>>10 & 0xf;
		mul = e>>14 & 7;
	}
	PMULDO |= 1<<2;			/* limit the current while it rises */
	field(&PMULDO, 0xf<<6 | 7<<3 | 1<<0, dref<<6 | mul<<3);
	PMULDO |= 1<<1;
	PMUPSRAM |= 1UL<<31;
	PMULDO &= ~(1<<2);
	delayus(1000);
}

static int
anawait(int n)
{
	uvlong t;

	for(t = machus(); ANACTL(n) & Anabusy;)
		if(machus() - t > Waitus)
			return -1;
	return 0;
}

/* change the bits of mask in register r of the MPLL */
static int
mpllreg(int r, int mask, int v)
{
	int n;

	n = (ANACONF2 & Mpllsel<<4) ? 0 : 1;
	ANACONF1 = ~(Mpllsel<<2) & 0xffffff;
	if(anawait(n) < 0)
		return -1;
	ANACTL(n) = Mpll | r<<8;
	if(anawait(n) < 0)
		return -1;
	v |= ANACTL(n)>>16 & 0xff & ~mask;
	ANACTL(n) = Mpll | r<<8 | v<<16 | Anawr;
	return anawait(n);
}

/* the PLL of the memories at 400 MHz, from the 40 MHz crystal */
static int
mpllon(void)
{
	uvlong t;
	int r, clk;

	PMUIMMCK |= 1<<22;
	PMUIMMCK |= 1<<30 | 1<<26;
	ALIVECLK |= 1UL<<31;
	PMUACTIVECK |= 1<<30 | 1<<26;

	clk = MODEMCLK & 1<<2;
	MODEMCLK |= 1<<2;
	r = mpllreg(1, 3<<0, 3<<0);
	r |= mpllreg(1, 1<<2, 1<<2);
	field(&MPLLDIV, 0x1f<<3, 9<<3);
	r |= mpllreg(3, 3<<4, 3<<4);
	r |= mpllreg(1, 1<<2, 0);
	PLLCAL &= ~(1<<9);
	field(&MPLLDIV, 0x1f<<3, (400*2/40 - 1)<<3);
	for(t = machus(); (PLLCAL & 1<<8) == 0;)
		if(machus() - t > Waitus){
			r = -1;
			break;
		}
	PLLCAL |= 1<<9;
	if(!clk)
		MODEMCLK &= ~(1<<2);
	return r;
}

/* both controllers at 400 MHz / div */
static void
setclock(int div)
{
	ulong v;

	v = (div-1)<<16 | (div/2-1)<<8 | (div-1);
	MSPI3(0x14) = v;
	MSPI2(0x50) = v;
}

static void
setphase(int phase)
{
	field(&PAD(Dqs), 3<<1, phase<<1);
}

/* delay lines: the data pads (with CK and CS), and both edges of DQS */
static void
setdelay(int data, int dqs)
{
	int i;

	for(i = 0; i < Npad; i++)
		if(i == Dqs)
			field(&PAD(i), 0xf<<7 | 0xf<<18, dqs<<7 | dqs<<18);
		else
			field(&PAD(i), 0xf<<4, data<<4);
}

/* one command from MSPI3; the buffers are whole words */
static void
command(int cmd, ulong addr, int dummy, void *tx, int ntx, void *rx, int nrx)
{
	Romcmd c;

	c.cmd = cmd;
	c.cmdbits = 16;
	c.addr = &addr;
	c.addrbits = 32;
	c.tx = tx;
	c.txbits = ntx*8;
	c.rx = rx;
	c.rxbits = nrx*8;
	c.dummybits = dummy;
	romspimode(Cmdr, Opidtr);
	romspiconfig(Cmdr, &c);
	romspistart(Cmdr, rx, nrx, Cs1, 0);
}

/* mode registers come in pairs: r, and r+1 in the high byte */
static ulong
rdmode(int r, int n)
{
	ulong v;

	v = 0;
	command(Regread, r, Regdummy, nil, 0, &v, n);
	return v;
}

static void
wrmode(int r, ulong v)
{
	command(Regwrite, r, 0, &v, 2, nil, 0);
}

static int
readsback(void)
{
	ulong buf[Ntest/4];
	int o;

	memset(buf, 0, sizeof buf);
	for(o = 0; o < Ntest; o += Fifo)
		command(Syncread, Testaddr+o, Rddummy, nil, 0, (uchar*)buf+o, Fifo);
	return memcmp(buf, pattern, Ntest) == 0;
}

/* data and DQS delay of step i: from (0, 15) through (0, 0) to (15, 0) */
static void
delaystep(int i)
{
	if(i <= 15)
		setdelay(0, 15-i);
	else
		setdelay(i-15, 0);
}

/*
 * At full speed, find the first phase of DQS that reads the pattern right,
 * then the middle of the longest run of delays that always does.
 */
static int
tune(void)
{
	int i, j, phase, run, best, end;

	/* slowly, with nothing to tune */
	setclock(20);
	setphase(0);
	setdelay(0, 0);
	for(i = 0; i < Ntest; i += Fifo)
		command(Syncwrite, Testaddr+i, Wrdummy, (uchar*)pattern+i, Fifo, nil, 0);

	MSPI3(0xD4) &= ~(1<<1);		/* fixed latency */
	setclock(2);
	run = best = end = 0;
	for(i = 0; i < 4; i++){
		setphase(i);
		run = readsback() ? run+1 : 0;
		if(run > best){
			best = run;
			end = i;
		}
	}
	if(best == 0)
		return -1;
	phase = end-best+1;
	setphase(phase);

	run = best = end = 0;
	for(i = 0; i < Ndelay; i++){
		delaystep(i);
		for(j = 0; j < Ntries && readsback(); j++)
			;
		run = j == Ntries ? run+1 : 0;
		if(run > best){
			best = run;
			end = i;
		}
	}
	if(best < 2)
		return -1;
	delaystep(end - best/2);
	return 0;
}

/* how the cache reads and writes through MSPI2 */
static void
cacheaccess(void)
{
	field(&MSPI2(0x4C), 0xf0000000|0xffff, 15UL<<28 | Syncwrite);
	field(&MSPI2(0x48), 0xf0000000|0xffff, 15UL<<28 | Syncread);
	/* own commands and dummies, 8 lines, 32 bits of address */
	field(&MSPI2(0x40), 0x3f<<14 | 0x3f<<22 | 0x3f<<6,
		(32-1)<<14 | (Wrdummy-1)<<22 | (Rddummy-1)<<6 |
		1<<21 | 1<<20 | 1<<5 | 1<<4 | 1<<3 | 1<<0);
	/* 8 lines in every phase, not 16; level of the write dummy */
	field(&MSPI2(0x44), 1<<26 | 1<<27, 1<<23 | 0xf<<18);
	/* both edges, variable latency, no byte swap */
	field(&MSPI2(0xD8), 1<<3 | 1<<2, 1<<1 | 1<<0);
	MSPI2(0x0C) |= 1<<26 | 1<<25;	/* join bursts */
	field(&MSPI2(0x3C), 1UL<<31, 1<<0);	/* AXI on */
}

static void
map(ulong size)
{
	ulong i;

	field(&MSPI2(0x384), 3<<3, 0);	/* 64 KB pages */
	for(i = 0; i < Nmmu; i++){
		MSPI2(0x380) = i;
		MSPI2(0x37C) = i < size/Psrampg ? i | Mmuvalid | Mmupsram : 0;
	}
	DCACHECTL &= ~(1<<0);		/* the external bus of the data cache */
}

/*
 * A word in every cache line holds its own address.  All are written before
 * the first is read, so nearly all come from the chip and not the cache.
 */
static int
check(ulong size)
{
	ulong a;

	for(a = PSRAMBASE; a < PSRAMBASE+size; a += 32)
		*(volatile ulong*)a = a ^ 0x5a6b7c8d;
	for(a = PSRAMBASE; a < PSRAMBASE+size; a += 32)
		if(*(volatile ulong*)a != (a ^ 0x5a6b7c8d))
			return -1;
	return 0;
}

/* returns the size in bytes, 0 if there is none that works */
ulong
psraminit(void)
{
	static uchar mbytes[8] = { 0, 4, 0, 8, 0, 16, 64, 32 };
	ulong v, size, buf;
	int i;

	poweron();
	if(mpllon() < 0){
		psramstatus = "the PLL does not lock";
		return 0;
	}

	PSRAMCLK |= 1<<8 | 1<<7 | 1<<0;	/* core, PLL and bus clocks */
	PSRAMCLK |= 1<<1;		/* reset */
	PSRAMCLK |= 1<<2;
	PSRAMCLK &= ~(1<<2);
	PSRAMCLK &= ~(1<<1);
	field(&PSRAMCLK, 3<<5, 1<<5);	/* from the MPLL */
	PSRAMCLK &= ~0x1ffffUL | 0x1ff;
	for(i = 0; i < Npad; i++)
		if(i == Dqs)
			field(&PAD(i), 7<<15, 2<<15);
		else
			field(&PAD(i), 7<<12, 2<<12);
	PAD(Dqs) |= Dqson;

	/* CS: 4 cycles before, 4 after, 3 between; split at 2 KB; no ECC */
	field(&MSPI2(0x1A0), 0x1f<<2 | 0x1f<<7 | 0x3f<<25 | 1<<16,
		(4-1)<<2 | (4-1)<<7 | (3-1)<<25 | 1UL<<31 | 1<<1 | 1<<0);
	field(&MSPI2(0x174), 1<<20, 3<<18);
	field(&MSPI2(0x130), 7<<0, 3<<0);	/* machine mode: read, write */
	setclock(2);
	MSPI2(0x190) |= 1<<5;		/* DLL */
	MSPI2(0x180) |= 1<<5;

	/* fixed latency 14, full drive; write latency 7; 2 KB bursts, x8 */
	v = rdmode(0, 2);
	wrmode(0, (v & ~0x3fUL) | 1<<5 | 4<<2 | 0);
	v = rdmode(4, 2);
	wrmode(4, (v & ~0xe0UL) | 1<<5);
	v = rdmode(8, 1);
	wrmode(8, (v & ~0x4fUL) | 1<<3 | 3);

	buf = 0x5a6b7c8d;
	command(Syncwrite, 0, Wrdummy, &buf, 4, nil, 0);
	buf = 0;
	command(Syncread, 0, Rddummy, nil, 0, &buf, 4);
	if(buf != 0x5a6b7c8d){
		psramstatus = "no chip answers";
		return 0;
	}
	size = mbytes[rdmode(2, 2) & 7] * 1024*1024;
	if(size == 0){
		psramstatus = "unknown density";
		return 0;
	}

	cacheaccess();
	if(tune() < 0){
		psramstatus = "no timing reads it right";
		return 0;
	}
	MSPI2(0xD8) |= 1<<1;
	MSPI3(0xD4) |= 1<<1;
	map(size);
	if(check(size) < 0){
		psramstatus = "memory test failed";
		return 0;
	}
	psramstatus = "ok";
	return size;
}
