/*
 * ESP32-S31 registers and pins, for the drivers.
 */
#define	REG32(a)	(*(volatile ulong*)(a))

#define	CLKRST(o)	REG32(0x20587000+(o))	/* clocks and resets */
#define	IOMUX(pin)	REG32(0x20582000+4*(pin))

/* interrupt matrix sources */
enum {
	Srclcd		= 13,
	Srcsystimer0	= 33,
};

/* peripheral signals of the GPIO matrix */
enum {
	Sigi2c1scl	= 70,
	Sigi2c1sda	= 71,
	Sigledc0	= 126,		/* and the next, for its channels */
	Siglcdpclk	= 149,
	Siglcdde	= 151,
	Siglcdhsync	= 152,
	Sigrmtout1	= 247,
	Siggpio		= 256,		/* the pin's own output bit */
};

/* machine.c */
void	intrenable(int, void (*)(void));
void	cpuslow(int);			/* from the crystal, or as it started; at splhi */
int	cpumhz(void);
/* gpio.c */
void	gpioout(int, int);		/* pin driven by a signal */
void	gpiood(int, int);		/* pin, signal: open drain, pull-up, both ways */
void	gpiofunc(int, int);		/* pin given to a dedicated function */
void	gpioset(int, int);		/* level of a Siggpio pin */
void	gpioin(int);			/* input, with a pull-up */
int	gpioget(int);
/* i2c.c: polled, from a process; 0 or -1 */
void	i2cinit(int, int);		/* sda, scl */
int	i2cprobe(int);
int	i2cwr(int, int, uchar*, int);	/* address, register, data, count */
int	i2crd(int, int, uchar*, int);

extern	int	romcachewb(ulong, ulong, ulong);	/* linker.ld */
#define	dcachewb(p, n)	romcachewb(1<<4, (ulong)(p), (n))
