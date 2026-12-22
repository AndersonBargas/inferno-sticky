/*
 * ESP32-S31 pins: the IO MUX and the GPIO matrix.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"

#define	GPIO(o)		REG32(0x20583000+(o))
/* output, set and clear, and output enable: a bank for each 32 pins */
#define	OUTSET(pin)	GPIO(0x08 + 12*((pin)/32))
#define	OUTCLR(pin)	GPIO(0x0C + 12*((pin)/32))
#define	ENSET(pin)	GPIO(0x38 + 12*((pin)/32))
#define	ENCLR(pin)	GPIO(0x3C + 12*((pin)/32))
#define	LEVEL(pin)	GPIO(0x64 + 4*((pin)/32))
#define	INTCLR(pin)	GPIO(0x7C + 12*((pin)/32))
#define	PINCONF(pin)	GPIO(0xF4 + 4*(pin))
#define	INSEL(sig)	GPIO(0x2F4 + 4*(sig))
#define	OUTSEL(pin)	GPIO(0xAF4 + 4*(pin))

enum {
	/* IOMUX; the drive strength, bits 10-11, stays as it is */
	Fpulldown	= 1<<7,
	Fpullup		= 1<<8,
	Finput		= 1<<9,
	Fsel		= 12,		/* function, 3 bits; 1 is the matrix */
	Fmask		= 7<<Fsel | Finput | Fpullup | Fpulldown,
	/* PINCONF */
	Opendrain	= 1<<2,
	Anyedge		= 3<<7,
	Intr0		= 1<<13,
	/* INSEL */
	Inmatrix	= 1<<9,
};

void
gpioset(int pin, int v)
{
	if(v)
		OUTSET(pin) = 1<<(pin%32);
	else
		OUTCLR(pin) = 1<<(pin%32);
}

void
gpiofunc(int pin, int fn)
{
	IOMUX(pin) = IOMUX(pin) & ~Fmask | fn<<Fsel;
}

/* an input with a pull-up */
void
gpioin(int pin)
{
	ENCLR(pin) = 1<<(pin%32);
	IOMUX(pin) = IOMUX(pin) & ~Fmask | 1<<Fsel | Finput | Fpullup;
}

void
gpiosignal(int pin, int sig)
{
	INSEL(sig) = Inmatrix | pin;
}

static int	intrpin;
static void	(*intrfn)(void);

static void
gpiointrs(void)
{
	INTCLR(intrpin) = 1<<(intrpin%32);
	intrfn();
}

void
gpiointr(int pin, void (*f)(void))
{
	if(intrfn != nil)
		panic("gpiointr: pin %d", pin);
	intrpin = pin;
	intrfn = f;
	INTCLR(pin) = 1<<(pin%32);
	intrenable(Srcgpio, gpiointrs);
	PINCONF(pin) = Anyedge|Intr0;
}

int
gpioget(int pin)
{
	return LEVEL(pin)>>(pin%32) & 1;
}

void
gpioout(int pin, int sig)
{
	PINCONF(pin) = 0;
	OUTSEL(pin) = sig;
	ENSET(pin) = 1<<(pin%32);
	gpiofunc(pin, 1);
}

void
gpiood(int pin, int sig)
{
	gpioset(pin, 1);
	PINCONF(pin) = Opendrain;
	OUTSEL(pin) = sig;
	INSEL(sig) = Inmatrix | pin;
	ENSET(pin) = 1<<(pin%32);
	IOMUX(pin) = IOMUX(pin) & ~Fmask | 1<<Fsel | Finput | Fpullup;
}
