/*
 * The front light: cool and warm LEDs, each on a PWM pin (LEDC).
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "board.h"
#include "epd.h"

#define	LEDC(o)		REG32(0x20392000+(o))
#define	CH(n, o)	LEDC(0x14*(n)+(o))

enum {
	/* a channel */
	Cconf		= 0x00,			/* timer 0 */
	  Cout		= 1<<2,
	  Cupdate	= 1<<4,
	Cduty		= 0x08,			/* 4 bits of fraction */
	Cconf1		= 0x0C,
	  Cstart	= 1UL<<31,

	Tconf		= 0xA0,			/* timer 0 */
	  Tupdate	= 1<<26,
	Gconf		= 0x100,		/* a word a channel: ranges of a fade */
	Chpower		= 0x174,
	Tpower		= 0x178,
	Gram		= 0x400,		/* ranges, 16 words a channel */
	  Gnone		= 1<<21 | 3,		/* one step of nothing */

	Bits		= 10,			/* 20 kHz, from the 40 MHz crystal */
	Div		= 500,			/* 1.953 << 8 */

	/* the maker's firmware never goes over this duty; % */
	Maxduty		= 10,
};

static QLock	lightlock;
static int	bright;				/* % of what is allowed; 0: off */
static int	warm = 50;			/* %: 0 cool, 100 warm */
static int	lastbright = 40;

static void
duty(int ch, int v)
{
	CH(ch, Cduty) = v<<4;
	CH(ch, Cconf) = Cout;
	CH(ch, Cconf1) = Cstart;
	CH(ch, Cconf) = Cout | Cupdate;
}

static int
mix(int pc)
{
	pc *= 2;
	return pc > 100 ? 100 : pc;
}

void
lightset(int b, int w)
{
	int d;

	qlock(&lightlock);
	bright = b;
	warm = w;
	if(b > 0)
		lastbright = b;
	d = ((1<<Bits)-1)*b*Maxduty/10000;
	duty(0, d*mix(100-w)/100);
	duty(1, d*mix(w)/100);
	qunlock(&lightlock);
}

void
lightget(int *b, int *w)
{
	*b = bright;
	*w = warm;
}

void
lighttoggle(void)
{
	lightset(bright > 0 ? 0 : lastbright, warm);
}

void
lightinit(void)
{
	int i;

	REG32(0x20586208) = 1<<3 | 2;		/* its memory, out of low power */
	CLKRST(0x148) |= 1<<0;
	CLKRST(0x148) |= 1<<1;			/* reset */
	CLKRST(0x148) &= ~(1<<1);
	CLKRST(0x148) = CLKRST(0x148) & ~(3<<3) | 1<<5;	/* crystal */
	LEDC(Tpower) = 1<<0;
	LEDC(Chpower) = 1<<1 | 1<<0;
	LEDC(Tconf) = Div<<5 | Bits;
	LEDC(Tconf) = Tupdate | Div<<5 | Bits;
	for(i = 0; i < 2; i++){
		LEDC(Gram + 0x40*i) = Gnone;
		LEDC(Gconf + 4*i) = 1;
		CH(i, 0x04) = 0;
	}
	lightset(0, warm);
	gpioout(BOARD_LIGHT_COOL, Sigledc0);
	gpioout(BOARD_LIGHT_WARM, Sigledc0+1);
}
