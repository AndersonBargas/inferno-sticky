/*
 * Buzzer on the Seeed reTerminal Sticky: GPIO48 (Seeed "Hardware
 * Overview" and the solar_os manifest, which declares audio-pwm at
 * pwm=48).
 *
 * The kernel in this port has neither a timer interrupt nor a LEDC
 * driver, so the tone is generated in software: toggle the pad with
 * microdelay(half period).  A pad already validated on silicon (the same
 * path as the e-ink and touch) plus a microdelay loop needs no new
 * register -- preferable to risking the LEDC with no way to test it here.
 *
 * The price is that beep() blocks the CPU for the requested time: with
 * no preemption, the caller holds the kernel.  Hence the 1000 ms cap and
 * a sched() every ~100 periods, so the touch/epd kproc and the shell do
 * not stop during a long beep; the beep comes out slightly longer than
 * requested (other processes' time is charged in the middle).
 *
 * /dev/buzzer accepts "freq ms" (ms optional, 200 by default):
 *     echo 440 200 > /dev/buzzer
 * One beep at a time: if another process is already beeping, the write
 * fails with "buzzer ocupado" instead of mixing the two waveforms.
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
	MSMAX		= 1000,		/* cap: beep blocks the CPU (see above) */
	YIELDMS		= 10,		/* yield the CPU at least every 10 ms */
};

static Lock	buzlk;
static int	buzbusy;
static int	lastfreq, lastms;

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

/*
 * Beep: square wave of `freq` Hz for `ms` ms.  Returns 0, or -1 if
 * another process is already beeping (in that case nothing is played).
 */
int
beep(int freq, int ms)
{
	int half, cycles, i, every;

	if(freq <= 0)
		freq = FDEF;
	if(freq < FMIN)
		freq = FMIN;
	if(freq > FMAX)
		freq = FMAX;
	if(ms <= 0)
		ms = MSDEF;
	if(ms > MSMAX)
		ms = MSMAX;

	lock(&buzlk);
	if(buzbusy){
		unlock(&buzlk);
		return -1;
	}
	buzbusy = 1;
	lastfreq = freq;
	lastms = ms;
	unlock(&buzlk);

	print("buzzer: %d Hz por %d ms\n", freq, ms);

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

/*
 * Called once at boot: GPIO48 as an output at 0 (silence).  It always
 * "works" -- there is no possible probe for a buzzer.
 */
int
buzzerinit(void)
{
	i2cpinconf(PBUZ, 0, 0);
	i2cpinset(PBUZ, 0);
	print("buzzer: gpio %d, tom por software (20..20000 Hz, ate' %d ms)\n", PBUZ, MSMAX);
	return 0;
}
