/*
 * ESP32-S31 I2C1 as a master at 100 kHz, polled.  Transfers are short
 * (registers of the board's chips) and come from processes only.
 *
 * The controller runs a list of up to 8 commands over a 32-byte FIFO.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"

#define	I2C(o)		REG32(0x20386000+(o))
#define	I2CCLK		CLKRST(0xE0)

enum {
	/* registers */
	Rlow		= 0x00,
	Rctl		= 0x04,
	  Cmaster	= 1<<4,
	  Cstart	= 1<<5,
	  Cfsmreset	= 1<<10,
	  Cupdate	= 1<<11,
	Rtimeout	= 0x0C,
	  Ton		= 1<<5,
	Rfifoconf	= 0x18,
	  Frxreset	= 1<<12,
	  Ftxreset	= 1<<13,
	Rdata		= 0x1C,
	Rintraw		= 0x20,
	Rintclr		= 0x24,
	  Iarblost	= 1<<5,
	  Idone		= 1<<7,
	  Itimeout	= 1<<8,
	  Inack		= 1<<10,
	Rsdahold	= 0x30,
	Rsdasample	= 0x34,
	Rhigh		= 0x38,
	Rstarthold	= 0x40,
	Rstartsetup	= 0x44,
	Rstophold	= 0x48,
	Rstopsetup	= 0x4C,
	Rfilter		= 0x50,
	Rcmd		= 0x58,

	/* commands: a byte count and flags in the low bits */
	Kwrite		= 1<<11 | 1<<8,		/* and check the ACKs */
	Kstop		= 2<<11,
	Kread		= 3<<11,
	  Knack		= 1<<10,
	Kstart		= 6<<11,

	Fifolen		= 32,
	Half		= 40000000/100000/2,	/* crystal cycles in half a bit */
	Highwait	= Half/2 - 2,
};

static QLock	i2clock;

void
i2cinit(int sda, int scl)
{
	I2CCLK |= 1<<0;				/* bus clock */
	I2CCLK |= 1<<1;				/* reset */
	I2CCLK &= ~(1<<1);
	I2CCLK = 1<<4 | 1<<0;			/* from the crystal, undivided */
	I2C(Rctl) = Cmaster;			/* open drain */
	I2C(Rlow) = Half-1;
	I2C(Rhigh) = Highwait<<9 | (Half-Highwait);
	I2C(Rsdahold) = Half/4 - 1;
	I2C(Rsdasample) = Half/2 - 1;
	I2C(Rstarthold) = Half-1;
	I2C(Rstartsetup) = Half-1;
	I2C(Rstophold) = Half-1;
	I2C(Rstopsetup) = Half-1;
	I2C(Rtimeout) = Ton | 19;		/* 2^19 cycles, 13 ms: chips may hold SCL */
	I2C(Rfilter) = 1<<9 | 1<<8 | 7<<4 | 7;
	I2C(Rctl) = Cmaster | Cupdate;
	gpiood(sda, Sigi2c1sda);
	gpiood(scl, Sigi2c1scl);
}

/* one transaction: start, nw bytes out, nr in, stop; with i2clock */
static int
i2cxfer(int addr, uchar *w, int nw, uchar *r, int nr)
{
	ulong st;
	uvlong t;
	int i, n;

	I2C(Rfifoconf) |= Frxreset | Ftxreset;
	I2C(Rfifoconf) &= ~(Frxreset | Ftxreset);
	I2C(Rintclr) = ~0;

	n = 0;
	I2C(Rcmd+4*n++) = Kstart;
	I2C(Rcmd+4*n++) = Kwrite | (nw+1);
	I2C(Rdata) = addr<<1 | (nr > 0);
	for(i = 0; i < nw; i++)
		I2C(Rdata) = w[i];
	if(nr > 1)
		I2C(Rcmd+4*n++) = Kread | (nr-1);
	if(nr > 0)
		I2C(Rcmd+4*n++) = Kread | Knack | 1;
	I2C(Rcmd+4*n) = Kstop;
	I2C(Rctl) = Cmaster | Cupdate;
	I2C(Rctl) = Cmaster | Cstart;

	t = machus();
	do{
		st = I2C(Rintraw);
		if(st & Idone)
			break;
		if(machus() - t > 50000)	/* a full FIFO takes 3 ms */
			st = Itimeout;
	}while((st & (Iarblost|Itimeout|Inack)) == 0);
	if(st & (Iarblost|Itimeout|Inack)){
		/* after a NACK the controller still sends the stop */
		while((I2C(Rintraw) & Idone) == 0 && machus() - t < 50000)
			;
		I2C(Rctl) = Cmaster | Cfsmreset | Cupdate;
		return -1;
	}
	for(i = 0; i < nr; i++)
		r[i] = I2C(Rdata);
	return 0;
}

int
i2cprobe(int addr)
{
	int r;

	qlock(&i2clock);
	r = i2cxfer(addr, nil, 0, nil, 0);
	qunlock(&i2clock);
	return r;
}

int
i2cwr(int addr, int reg, uchar *p, int n)
{
	uchar b[Fifolen-1];
	int r;

	if(n > (int)sizeof b - 1)
		return -1;
	b[0] = reg;
	memmove(b+1, p, n);
	qlock(&i2clock);
	r = i2cxfer(addr, b, n+1, nil, 0);
	qunlock(&i2clock);
	return r;
}

/* a stop between the register and the data, as all the chips here accept */
int
i2crd(int addr, int reg, uchar *p, int n)
{
	uchar b;
	int r;

	if(n < 1 || n > Fifolen)
		return -1;
	b = reg;
	qlock(&i2clock);
	r = i2cxfer(addr, &b, 1, nil, 0);
	if(r == 0)
		r = i2cxfer(addr, nil, 0, p, n);
	qunlock(&i2clock);
	return r;
}
