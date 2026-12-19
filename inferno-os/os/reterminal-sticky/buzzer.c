/*
 * Buzzer on the Seeed reTerminal Sticky: GPIO48 (Seeed "Hardware
 * Overview" and the solar_os manifest, which declares audio-pwm at
 * pwm=48), a passive buzzer: it needs a square wave.
 *
 * The wave comes from the LEDC peripheral (low-speed timer 0, channel 0,
 * clocked by the 40 MHz XTAL so a CPU frequency change does not detune
 * it), routed to GPIO48 through the GPIO matrix.  The CPU only starts and
 * stops it: beep() returns at once and a small kproc silences the pin
 * when the time is up.  A newer beep replaces the one playing.
 *
 * The old software tone (toggle the pad with microdelay, which held the
 * CPU for the whole beep) stays as a fallback for a unit where the LEDC
 * stays silent: "sw 440 200" on /dev/buzzer, or "mode sw" to use it for
 * every beep (the keyboard ticks and the beepbeat too).
 *
 * /dev/buzzer accepts "freq [ms]" (ms 200 by default, up to 10 s):
 *     echo 440 200 > /dev/buzzer
 *     echo 0 > /dev/buzzer          # silence now
 *     echo mode sw > /dev/buzzer    # or "mode ledc"
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

enum {
	PBUZ		= BOARD_BUZZER,
	FMIN		= 20,		/* below this it is not a tone, it is a click */
	FMAX		= 20000,
	FDEF		= 440,		/* la' 4 */
	MSDEF		= 200,
	MSMAX		= 10000,	/* LEDC: the CPU is free while it plays */
	MSMAXSW		= 1000,		/* software tone: it holds the CPU */
	YIELDMS		= 10,		/* sw: yield the CPU at least every 10 ms */

	XTALHZ		= 40000000,	/* LEDC clock source (LEDC_CONF sel 3) */
	LedcSig		= 73,		/* LEDC_LS_SIG_OUT0_IDX (gpio_sig_map.h) */
	GpioSig		= 256,		/* SIG_GPIO_OUT_IDX: plain GPIO output */
};

/* registers (ESP32-S3 TRM; IDF soc/ledc_reg.h, system_reg.h, gpio_reg.h) */
#define	R(a)		(*(volatile ulong*)(a))
#define	MS2TK(ms)	(((ms)*HZ+999)/1000)
#define	PERIPCLKEN0	R(0x600C0018)	/* SYSTEM_PERIP_CLK_EN0 */
#define	PERIPRSTEN0	R(0x600C0020)	/* SYSTEM_PERIP_RST_EN0 */
#define	LEDCBIT		(1<<11)		/* SYSTEM_LEDC_CLK_EN / _RST */
#define	CH0CONF0	R(0x60019000)	/* LEDC_LSCH0_CONF0 */
#define	CH0HPOINT	R(0x60019004)
#define	CH0DUTY		R(0x60019008)
#define	CH0CONF1	R(0x6001900C)
#define	T0CONF		R(0x600190A0)	/* LEDC_LSTIMER0_CONF */
#define	LEDCCONF	R(0x600190D0)	/* LEDC_CONF */
#define	OUTSEL(p)	R(0x60004554 + 4*(p))	/* GPIO_FUNCn_OUT_SEL_CFG */

enum {
	/* CH0CONF0 */
	ChSigOutEn	= 1<<2,
	ChParaUp	= 1<<4,
	/* CH0CONF1: duty_start, duty_inc, duty_num=1, duty_cycle=1 */
	ChDutyStart	= (1UL<<31)|(1<<30)|(1<<20)|(1<<10),
	/* T0CONF */
	TRst		= 1<<23,
	TParaUp		= 1<<25,
	/* LEDCCONF */
	LedcClkEn	= 1UL<<31,
	LedcXtal	= 3,
};

static Lock	buzlk;
static int	buzbusy;		/* software tone running */
static int	lastfreq, lastms;
static int	buzmode;		/* 0 = LEDC, 1 = software */
static int	ledcok;
static ulong	buzend;			/* MACHP(0)->ticks when the tone stops, 0 = silent */
static Rendez	buzr;
static int	buzkproc;

/*
 * Text of /dev/buzzer: "440 200" from the last request (0 0 if none).
 */
int
buzzerlast(int *freq, int *ms)
{
	lock(&buzlk);
	*freq = lastfreq;
	*ms = lastms;
	unlock(&buzlk);
	return 0;
}

char*
buzzermode(void)
{
	return buzmode ? "sw" : "ledc";
}

int
buzzersetmode(char *m)
{
	if(strcmp(m, "sw") == 0)
		buzmode = 1;
	else if(strcmp(m, "ledc") == 0 && ledcok)
		buzmode = 0;
	else
		return -1;
	return 0;
}

static void
clampfreq(int *freq, int *ms, int msmax)
{
	if(*freq < FMIN)
		*freq = FMIN;
	if(*freq > FMAX)
		*freq = FMAX;
	if(*ms <= 0)
		*ms = MSDEF;
	if(*ms > msmax)
		*ms = msmax;
}

/* ---------------------------------------------------------------- LEDC */

/*
 * Program timer 0 for `freq' Hz: the largest duty resolution (up to 14
 * bits) whose divider still fits the 10.8 fixed-point CLK_DIV field,
 * and channel 0 at 50% duty.
 */
static void
ledcstart(int freq)
{
	ulong div256;
	int res;

	for(res = 14; res > 1; res--){
		div256 = (uvlong)XTALHZ*256 / ((uvlong)freq << res);
		if(div256 >= 256 && div256 < (1024UL<<8))
			break;
	}
	T0CONF = (div256 << 4) | res;
	T0CONF |= TParaUp;
	CH0HPOINT = 0;
	CH0DUTY = (1UL << (res-1)) << 4;	/* 50%, 4 fractional bits */
	CH0CONF0 = ChSigOutEn;			/* timer 0, idle low */
	CH0CONF1 = ChDutyStart;
	CH0CONF0 = ChSigOutEn | ChParaUp;
	OUTSEL(PBUZ) = LedcSig;
}

static void
ledcstop(void)
{
	CH0CONF0 = 0;				/* output off, idle level 0 */
	CH0CONF0 = ChParaUp;
	OUTSEL(PBUZ) = GpioSig;
	i2cpinset(PBUZ, 0);
}

static int
buzdue(void*)
{
	return buzend != 0;
}

/*
 * Silences the pin when the current beep's time is up.  A newer beep
 * moves buzend and wakes it up again.
 */
static void
buzzerkproc(void*)
{
	long left;

	for(;;){
		sleep(&buzr, buzdue, nil);
		for(;;){
			lock(&buzlk);
			left = (long)(buzend - MACHP(0)->ticks);
			if(buzend == 0 || left <= 0){
				if(buzend != 0)
					ledcstop();
				buzend = 0;
				unlock(&buzlk);
				break;
			}
			unlock(&buzlk);
			tsleep(&up->sleep, return0, nil, TK2MS(left));
		}
	}
}

/* ------------------------------------------------------------ software */

static int
beepsw(int freq, int ms)
{
	int half, cycles, i, every;

	clampfreq(&freq, &ms, MSMAXSW);
	lock(&buzlk);
	if(buzbusy){
		unlock(&buzlk);
		return -1;
	}
	buzbusy = 1;
	lastfreq = freq;
	lastms = ms;
	unlock(&buzlk);

	half = 500000/freq;		/* half period in microdelay() */
	if(half < 2)
		half = 2;
	cycles = freq*ms/1000;		/* number of whole periods */
	if(cycles <= 0)
		cycles = 1;
	/* yield the CPU at a fixed period in ms (not in periods): at 440 Hz
	 * one period costs 2.3 ms, so NSCHED=100 would mean 450 ms of a
	 * stalled console; now it is at most YIELDMS. */
	every = YIELDMS*1000/(2*half);
	if(every < 1)
		every = 1;
	for(i = 0; i < cycles; i++){
		i2cpinset(PBUZ, 1);
		microdelay(half);
		i2cpinset(PBUZ, 0);
		microdelay(half);
		if(every == 1 || (i % every) == (every-1)){
			if(up != nil)
				sched();
		}
	}
	i2cpinset(PBUZ, 0);

	lock(&buzlk);
	buzbusy = 0;
	unlock(&buzlk);
	return 0;
}

/* --------------------------------------------------------------- entry */

/*
 * Beep: square wave of `freq' Hz for `ms' ms.  With the LEDC it returns
 * at once; freq 0 silences.  Returns 0, or -1 if the software tone is
 * already playing.
 */
int
beep(int freq, int ms)
{
	if(buzmode || !ledcok)
		return freq > 0 ? beepsw(freq, ms) : 0;
	if(freq <= 0){
		lock(&buzlk);
		if(buzend != 0)
			ledcstop();
		buzend = 0;
		unlock(&buzlk);
		return 0;
	}
	clampfreq(&freq, &ms, MSMAX);
	lock(&buzlk);
	lastfreq = freq;
	lastms = ms;
	ledcstart(freq);
	buzend = MACHP(0)->ticks + MS2TK(ms);
	if(buzend == 0)
		buzend = 1;
	unlock(&buzlk);
	wakeup(&buzr);
	return 0;
}

int
beepsoft(int freq, int ms)
{
	return beepsw(freq <= 0 ? FDEF : freq, ms);
}

/*
 * Called once at boot: GPIO48 as an output at 0 (silence), the LEDC
 * clocked and out of reset, and the kproc that ends the beeps.  It always
 * "works" -- there is no possible probe for a buzzer.
 */
int
buzzerinit(void)
{
	i2cpinconf(PBUZ, 0, 0);
	i2cpinset(PBUZ, 0);

	PERIPCLKEN0 |= LEDCBIT;
	PERIPRSTEN0 |= LEDCBIT;
	PERIPRSTEN0 &= ~LEDCBIT;
	LEDCCONF = LedcClkEn | LedcXtal;
	T0CONF = TRst;
	T0CONF = 0;
	ledcstop();
	ledcok = 1;
	if(!buzkproc){
		buzkproc = 1;
		kproc("buzzer", buzzerkproc, nil, 0);
	}
	print("buzzer: gpio %d, LEDC (20..20000 Hz, up to %d ms; \"mode sw\" goes back to the software tone)\n",
		PBUZ, MSMAX);
	return 0;
}
