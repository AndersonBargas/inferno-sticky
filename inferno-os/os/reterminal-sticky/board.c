/*
 * Seeed reTerminal Sticky: bring-up of the board's devices.
 *
 * The SoC code (../esp32s3/main.c) calls two hooks:
 *   boardearly()  first thing in main(), before the clock and console
 *                 (the power latch: on battery the rail only stays up
 *                 while the user holds Power);
 *   boardinit()   from the boot kproc, with the scheduler running: power
 *                 button, e-ink panel, touch, sensors and buttons, after
 *                 the saved settings of /data (boardload).
 * Moved here from main.c; the comments keep their history.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"
#include "../port/error.h"
#include "kernel.h"

void
boardearly(void)
{
	/* PWR_HOLD=GPIO45, PWR_LOCK=GPIO46 (see power.c, docs/port-plan.md §71) */
	powerhold();
}

/*
 * Automatic framebuffer dump (RLE) after boot.
 *
 * OFF by default (FBDUMPMS=0): this port still has no timer interrupt
 * (clock.c), so there is no tsleep -- the delay is a delay()+sched() loop
 * that eats CPU and delays the boot (a lot in QEMU).  The normal trigger is
 * Ctrl-P on the console (uart.c), which dumps immediately.  For an
 * automatic dump:
 *   make image INITMOD=/dis/wm/wm.dis FBDUMPMS=20000
 */
#ifndef FBDUMPMS
#define FBDUMPMS 0
#endif

static void
fbdumpkproc(void *arg)
{
	int i;

	USED(arg);
	for(i = 0; i < FBDUMPMS/10; i++){
		delay(10);
		sched();
	}
	fbdump();
}

/*
 * Synthetic pointer injection, to validate the kernel -> #m/devpointer ->
 * wm path in QEMU (QEMU does not emulate the GT911):
 *
 *   make image INITMOD=/dis/wm/wm.dis TOUCHTEST=1
 *
 * Five seconds after boot (the wm has drawn), "drags" the pointer from
 * (120,60) to (240,120) and releases.  With the wm.b touch debug, the wm
 * paints the 7x7 mark at each point and the epd refreshes; the kernel log
 * shows the same events the GT911 will produce on silicon.
 */
#ifdef TOUCHTEST
static void
touchtestkproc(void *arg)
{
	static int px[] = {120, 150, 180, 210, 240};
	static int py[] = {60, 75, 90, 105, 120};
	int i;

	USED(arg);
	for(i = 0; i < 500; i++){
		delay(10);
		sched();
	}
	print("touch: TESTE sintetico (TOUCHTEST) sem GT911\n");
	mousetrack(1, px[0], py[0], 0);
	for(i = 1; i < nelem(px); i++){
		delay(20);
		sched();
		mousetrack(1, px[i], py[i], 0);
	}
	delay(20);
	sched();
	mousetrack(0, px[nelem(px)-1], py[nelem(px)-1], 0);
	print("touch: TESTE sintetico terminou\n");
	/* kproc must not return: kproctramp does `j 1b` and the CPU stays stuck */
	for(;;)
		tsleep(&up->sleep, return0, nil, 60000);
}
#endif

#ifdef LATEINIT
static void	lateinitkproc(void*);
#endif

/*
 * The board's settings saved in /data, applied once at boot (main.c
 * mounts /data before boardinit).  Each file holds one word, written by
 * the `charge' and `sound' commands (appl/sticky/cmd); /data does not
 * truncate, so trailing blanks are ignored.
 *
 *   /data/charge   off: the charger stays off (powerhold turned it on),
 *                  for a Sticky that lives on USB.  /dev/charge reads it.
 *   /data/sound    on: the release tick of the buttons (buttons.c `sound',
 *                  off at boot).  /dev/buttonsctl "sound on|off".
 *   /data/uartlog  off: the kernel's print stays off the UART (uart.c
 *                  `uartquiet'; still in /dev/log).  /dev/logctl
 *                  "uart on|off" sets it and saves this file.
 *
 * A missing file, or any other word, keeps the boot default.
 */
void	chargeenable(int);	/* power.c */
extern int	sound;		/* buttons.c */

static int
dataword(char *name, char *w, int n)
{
	int fd, r, i;

	if(waserror())
		return -1;
	fd = kopen(name, OREAD);
	if(fd < 0){
		poperror();
		return -1;
	}
	r = kread(fd, w, n - 1);
	kclose(fd);
	poperror();
	if(r <= 0)
		return -1;
	w[r] = 0;
	for(i = 0; i < r && w[i] != ' ' && w[i] != '\t' && w[i] != '\n' && w[i] != '\r'; i++)
		;
	w[i] = 0;
	return i;
}

static void
boardload(void)
{
	char w[16];

	if(dataword("/data/charge", w, sizeof w) > 0 && strcmp(w, "off") == 0){
		chargeenable(0);
		print("charge: off (/data/charge)\n");
	}
	if(dataword("/data/sound", w, sizeof w) > 0 && strcmp(w, "on") == 0){
		sound = 1;
		print("sound: on (/data/sound)\n");
	}
	if(dataword("/data/uartlog", w, sizeof w) > 0 && strcmp(w, "off") == 0){
		print("uart: log off (/data/uartlog); echo uart on > /dev/logctl\n");
		uartquiet = 1;
	}
}

void	streamsinit(void);	/* devstreams.c */

void
boardinit(void)
{
	boardload();
	/* /mnt/streams: saved config and recorded history from /data; the
	 * samples start with the beat, after the sensors are probed */
	streamsinit();
	/* Power: the latch was already taken in main(); here only the state on
	 * the console and the Power button kproc (4 s panic, see power.c). */
	powerstatus();
	powerdump();
	kproc("power", powerkproc, nil, 0);
	/* Sticky e-ink panel (SSD1677).  If the probe fails, epdok stays 0, no
	 * kproc is created and the rest of the boot continues the same. */
	perfmark("epd0");
	epdinit();
	perfmark("epd");
	print("boot: apos epdinit (ok=%d)\n", epdok);
	if(epdok)
		kproc("epd", epdkproc, nil, 0);
	/*
	 * Capacitive touch (GT911, bit-banged I2C on GPIO2/3).  Back to the
	 * original place (before Dis): the previous round deferred this until
	 * after the first refresh and silicon went mute after the frame -- in
	 * this round the delta from the image that worked is zero.  It costs
	 * ~1.4 s (touch) + ~5.6 s (sensors) on silicon, but the first frame
	 * is what matters now and it comes later.
	 */
#ifdef LATEINIT
	/* touch and sensors AFTER the first frame: ~7 s of the ~11 s boot on
	 * silicon (touch 1.4 s + sensors 5.6 s).  The kproc waits for the
	 * first refresh to start (5 s cap). */
	kproc("lateinit", lateinitkproc, nil, 0);
#else
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	sensorsinit();
	perfmark("sens");
#endif
	/* The three physical buttons (GPIO4 Power, GPIO5 Up, GPIO6 Down).  In
	 * QEMU all three read 0 (the board's pull-up is missing), buttonsok
	 * stays 0, no kproc is created and the boot continues; device #B stays
	 * in the namespace (/dev/buttons, /dev/buttonsctl, /dev/buttonsinfo). */
	buttonsinit();
	perfmark("btn");
	if(buttonsok)
		kproc("buttons", buttonskproc, nil, 0);
	if(FBDUMPMS > 0)
		kproc("fbdump", fbdumpkproc, nil, 0);
#ifdef TOUCHTEST
	kproc("touchtest", touchtestkproc, nil, 0);
#endif
}

/*
 * Late init (performance session): touch and sensors AFTER the first pixel.
 * Wait for the epd to FINISH the first refresh (the glass already has Mesa
 * painted) and only then pay the GT911 probe and the sensor I2C scan --
 * both cost reset/conversion delay() and print several lines on the
 * console.
 *
 * Round 82: the wait was `for(i<500){ delay(10); sched(); }' looking at
 * `epdrefstart' (the refresh *started*).  Two problems measured on silicon
 * (§82): (1) `delay(10)' is a busy loop -- the kproc spent 10 ms burning
 * CPU each iteration and the next iteration only came ~28 ms later, so the
 * 5 s loop lasted 19 s (late0=21.5 s) and stole ~half the CPU right at
 * font opening and the first frame compose (fonts=21.5 s, compose=11.4 s);
 * (2) waking at the *start* of the refresh put touch and sensors (7 s of
 * delay()) on top of the plane transfer and waveform.
 *
 * Now: a real `tsleep' (the 100 Hz tick wakes the kproc -- same path as
 * MESATEST's testwait) and the condition is `epdrefdone' (the refresh
 * finished).  45 s cap: if the panel does not exist (!epdok) the init
 * leaves immediately, and if a refresh hangs, the beat watchdog clears
 * epdok after two aborts -- this loop must not trap touch forever.
 */
#ifdef LATEINIT
static void
lateinitkproc(void *arg)
{
	int i;
	uvlong t0;

	USED(arg);
	t0 = perfnowus();
	for(i = 0; i < 4500; i++){
		if(epdrefdone > 0 || !epdok)
			break;
		tsleep(&up->sleep, return0, nil, 10);
	}
	/*
	 * The cap only matters when the panel is alive and no refresh ever
	 * finished: !epdok is a normal "no panel" exit and the watchdog
	 * already named it.  One line, not a loop: this wait runs once.
	 */
	if(epdrefdone == 0 && epdok)
		timeoutlog("epdrefdone", (ulong)(perfnowus() - t0), 1);
	perfmark("late0");
	/* Capacitive touch (GT911, bit-banged I2C on GPIO2/3).  If the probe
	 * fails -- in QEMU, which does not emulate the controller -- touchok
	 * stays 0 and the kproc is born sleeping; the boot continues the
	 * same. */
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	/* Sticky sensors: PCF8563 RTC, SHT40, LSM6DS3TR-C IMU and the GPIO48
	 * buzzer (device #S serves /dev/rtc, /dev/th, /dev/imu, /dev/buzzer
	 * and /dev/scan). */
	sensorsinit();
	perfmark("sens");
	/* kproc must not return (kproctramp does `j 1b`) */
	for(;;)
		tsleep(&up->sleep, return0, nil, 60000);
}
#endif	/* LATEINIT */

/*
 * Light sleep (../esp32s3/sleep.c).  What wakes the Sticky: its three
 * buttons, nothing else (and the RTC timer when a time is given).  The
 * touch screen is deliberately left out -- in a pocket the glass is
 * touched all the time -- so before the sleep the GT911 is put to sleep
 * too and what it saw is thrown away on the way back.  The panel finishes
 * any refresh and powers its high voltage down; the glass keeps the
 * image.  The power latch (GPIO45/46) and the panel and touch rails keep
 * their levels: light sleep keeps every GPIO as it is.
 */
ulong
boardsleepmask(void)
{
	if(!buttonsok)
		return 0;	/* QEMU: no buttons, sleep only on a timer */
	return (1UL<<BOARD_BTN_POWER) | (1UL<<BOARD_BTN_UP) | (1UL<<BOARD_BTN_DOWN);
}

void
boardsleepprep(void)
{
	touchsuspend();
	epdsleeplock();
}

void
boardsleepwoke(ulong pins)
{
	buttonswoke(pins);	/* the waking press is not an event */
}

void
boardsleepdone(ulong pins)
{
	USED(pins);
	epdsleepunlock();
	touchresume();
}

char*
boardpinname(ulong pins)
{
	if(pins & (1UL<<BOARD_BTN_POWER))
		return "power";
	if(pins & (1UL<<BOARD_BTN_UP))
		return "up";
	if(pins & (1UL<<BOARD_BTN_DOWN))
		return "down";
	return "button";
}

/* 1 on battery, 0 on USB power (charging, full or idle), -1 no gauge */
int
boardonbattery(void)
{
	Bq27220 b;

	if(!bqok || bq27220read(&b) < 0)
		return -1;
	return strcmp(b.charge, "discharging") == 0;
}

ulong
boardinputs(void)
{
	return buttonsinputs() + touchinputs();
}
