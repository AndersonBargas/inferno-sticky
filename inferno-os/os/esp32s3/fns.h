#include "../port/portfns.h"

/*
 * ESP32-S3 specific entry points.
 */
void	archconfinit(void);
void	archreset(void);
void	clockinit(void);
void	clockcheck(void);
void	clockdiag(void);
void	clocksettrace(int);
char*	clockstatstr(char*, int);
void	clockintr(Ureg*, void*);
ulong	clockus(void);
extern	int	clockpreempt, clockirqtrace, clockok;
extern	ulong	clockirqs, clocklost, clockps0;
uvlong	clockus64(void);		/* us since boot */
void	dumpregs(Ureg*);
void	dumpproc(Proc*);
void	excp(Ureg*);
void	intr(Ureg*, void*);

/* intr.c: interrupt matrix, level-1 handlers and dispatcher */
void	intrinit(void);
void	intrdispatch(Ureg*);
int	intrroute(int, int);		/* peripheral source -> CPU line */
int	intrgetroute(int);
int	intrlevel(int);
void	intrsetenable(ulong);
ulong	intrgetenable(void);
ulong	intrgetpending(void);
ulong	intrgetps(void);
ulong	intrswtest(int);
ulong	ints_on(ulong);			/* line mask (IDF style) */
ulong	ints_off(ulong);
ulong	intrcount(int);
extern	ulong	intrspurious, intrstuck;
void	fatalfault(int, ulong, ulong, ulong);
void	intrputs(char*);
void	intrhexputs(ulong);
void	intrdecputs(ulong);

void	intrenable(int, void (*)(Ureg*, void*), void*, int);
void	intrdisable(int, void (*)(Ureg*, void*), void*, int);
void	intrclear(int, int);
void	intrmask(int, int);
void	intrunmask(int, int);
void	links(void);
void	machinit(void);
void	printexi(void);
void	uartinstall(void);
void	uartpoll(void);
void	uartkproc(void*);
void	fbdump(void);
void	delay(int);
int	cpuset(int);		/* 80, 160 or 240 MHz; -1 if unsupported */
int	cpumaxmhz(void);	/* 240, or 160 if the PLL is at 320 MHz */
void	clockdump(void);
extern int clockmhz;
ulong	clockuptimems(void);		/* ms since clockinit (uptime of /dev/power) */
uvlong	clockst(void);			/* raw SYSTIMER count, 16 MHz */
void	clockadvance(uvlong);		/* add the us of a light sleep to m->ticks */
void	clockskip(uvlong);		/* add us in which no tick ran */
void	wdtarm(int);
void	wdtfeed(void);
int	wdtpause(void);
void	wdtresume(int);

/* sleep.c: light sleep */
char*	lightsleep(int, char*);
void	sleepkproc(void*);
int	issleepcmd(char*);
char*	sleepctl(int, char**);
char*	sleepstr(char*, int);
void	sleepcounts(ulong*, ulong*, char**);
/* board hooks of the light sleep (weak defaults in boarddef.c) */
ulong	boardsleepmask(void);
void	boardsleepprep(void);
void	boardsleepdone(ulong);
void	boardsleepwoke(ulong);
void	sleephook(char*, void(*)(void), void(*)(void));	/* sleep.c */
void	kprocsure(char*, void(*)(void*));
void	devsquiet(void);
void	devsresume(void);
int	boardsleepdelegate(char*);
char*	boardpinname(ulong);
int	boardonbattery(void);
ulong	boardinputs(void);
ulong	screenmemsize(void);
uchar*	screenfb(int*, int*);
int	screensetscale(int);
extern int	scrscale;
int	epdinit(void);
void	epdkproc(void*);
int	epdbusy(void);		/* dirty/refresh in progress */
void	epdsetquiet(int);	/* base silence window (energy profile) */
void	epdcleansoon(int);	/* next refresh is a full; 1: in true greys */
void	epdsetdither(int);	/* grey dithered in the fast partial, or true grey */
extern	int	epddither;
char*	fullname(void);
void	epdwipe(int);		/* the glass black and white n times (epd.c) */
extern	int	epdmaxwait;	/* ms a pending drawing may wait for quiet (epd.c) */
void	epdsetmaxwait(int);
extern	int	epdcleanms;	/* quiet ms before a clean that is due (epd.c) */
void	epdsetcleanidle(int);
extern	int	epdpartall;	/* partials of any size before a clean (epd.c) */
void	epdsetcleanevery(int);
extern	int	epdfullmono;	/* fulls with the 0xF7 waveform (epd.c) */
extern	int	epdpulse;	/* partials with our waveform (epd.c) */
void	epdfadetest(int);
void	epdmarkdirty(int, int, int, int);
char*	epdwatch(void);
extern	volatile int epdphase, epdabort;
extern	int	epdok;
extern	ulong	epdflushcalls, epdflushnoepd, epdskiphash, epdskipaa,
		epdskipnofb, epdrefstart, epdrefdone;
int	touchinit(void);
void	touchkproc(void*);
void	touchrevive(void);
void	touchwakecmd(void);
void	touchsetwake(int);
void	touchforcedrearm(void);
void	touchstats(void);
int	touchlowpwr(int);
extern	int	touchok;
extern	int	touchwakeon;
void	touchwakeset(int);	/* idle wake interval (profile) */
void	touchsuspend(void);	/* light sleep: GT911 asleep, not a wake source */
void	touchresume(void);
ulong	touchinputs(void);
void	epdsleeplock(void);	/* light sleep: no refresh in flight */
void	epdsleepunlock(void);
void	buttonswoke(ulong);
void	sleeprequest(char*);	/* light sleep: swallow the waking press */
ulong	buttonsinputs(void);

/*
 * power.c: power latch (U3 74AHC1G79) and the Sticky's Power button.
 * PWR_HOLD = GPIO45 (D) and PWR_LOCK = GPIO46 (CP); powerhold() runs at
 * the start of main(), before anything slow.
 */
void	powerhold(void);
int	powerheld(void);
int	powerdown(void);
void	powerkproc(void*);
/*
 * buttons.c: the 3 physical buttons (GPIO4 Power, GPIO5 Up, GPIO6 Down)
 * and the #B device (/dev/buttons, /dev/buttonsctl, /dev/buttonsinfo).
 */
int	buttonsinit(void);
void	buttonskproc(void*);
extern	int	buttonsok;
void	powerstatus(void);
int	powerarm(int);			/* arming strategy (0..4, see power.c) */
void	powerdump(void);		/* raw registers of pads 45/46 */
void	padtest(void);			/* proves the pads drive */
int	holdtest(void);			/* release the pads: only U3 holds */
/* reterminal-sticky: batcrit.c (the decision), power.c (the power off) */
enum {
	BatCritN	= 3,		/* readings in a row */
	BatCritMs	= 10*1000,	/* between them */
	BatCritMv	= 3200,		/* the voltage limit, discharging */
	BatCritEmpty	= 200,		/* above it, still low if the gauge says 1% */
};
int	batcritical(int*, int, int, int, int);
int	batoffctl(char*);
void	powerkeypost(char*);
void	flashquiet(int);
void	powerbeep(int);			/* 2 s beep on the buzzer (test without UART) */
void	screeninit(void);
int	psraminit(void);
extern int	psramok;
extern ulong	psramsize;
extern char	*psramstatus;
extern char	*psramdetail;
extern int	psrammr0, psrammr1, psrammr2, psrammr8;
extern int	psramclkcore, psramclkflash, psramclkpsram, psramclkinit;
extern int	psramnbad;
extern ulong	psrambadaddr, psrambadexp, psrambadgot;
void	cacheinvalidate(ulong, ulong);

/*
 * flash.c: root FS window on the `rootfs' partition (cache MMU).
 * flashread()/flashat() work with offsets INSIDE the partition.
 */
int	flashinit(void);
int	flashread(ulong, void*, ulong);
void*	flashat(ulong);
int	flashpart(char*, ulong*, ulong*);
int	flashfind(int, int, char*, ulong*, ulong*, int*);
extern int	flashok;
extern ulong	flashrootoff, flashrootlen;
extern char	flashrootname[];
extern ulong	flashappoff, flashapplen;
extern int	flashappsub;

/*
 * flashwr.c: writes to the `data' partition (SPI1).  Offsets INSIDE the
 * partition; every operation is checked against flashwrlen.
 */
int	flashwrinit(void);
int	flashwrread(ulong, void*, ulong);
int	flashwrprog(ulong, void*, ulong);
int	flashwrerase(ulong, ulong);
int	flashwrprobe(void);
int	flashrgnerase(ulong, ulong, ulong, ulong);
/* ota.c: A/B slots, /dev/ota* */
void	otainit(void);
void	otastart(void);
char*	otabusy(void);		/* why the device must not sleep now, or nil */
int	flashrgnprog(ulong, ulong, ulong, void*, ulong);
int	flashrgnread(ulong, ulong, ulong, void*, ulong);
extern int	flashwrok;
extern ulong	flashwrbase, flashwrlen, flashwrid;
void	uartputs(char*, int);
void	uartputsecho(char*, int);
void	uartputc(int);
char*	uartstatstr(void);
extern int	uartstamp;	/* uart.c: time stamp on the kernel's UART lines */
extern int	uartquiet;	/* uart.c: kernel print kept off the UART */
int	uartgetc(void);
/* ramfs.c: writable FS (#R in RAM, #P in the log of the `data' partition) */
void	ramfsinit(void);
void	datafsinit(void);
int	datalog(char*, char*, int, ulong);

/* beat.c: "is the kernel alive?" instrumentation (`beat:' line on the console) */
void	beatstart(void);
void	boardearly(void);	/* os/<board>/board.c: first thing in main() */
void	boardinit(void);	/* os/<board>/board.c: the board's devices */
extern int	beatquiet;
void	beatcheck(void);
extern void	(*beathook)(void);
extern int	beatperiodms;
extern int	beatcpu;	/* CPU busy % over the last beat, -1 = unknown */	/* the beat period now (beat.c, beatset) */	/* board work on every beat line (bq27220.c) */
void	beattouch(int);
void	beatset(int);		/* period of the beat line (energy profile) */
void	beatrefresh(void);
void	beatdraw(void);
ulong	beatnowus(void);
extern void	(*pointerhook)(int);	/* port/devpointer.c */
extern void	(*drawwritehook)(void);	/* port/devdraw.c */
extern int	dumpquiet;	/* screen.c: fbdump owns the UART */
extern int	kprintmute;	/* klog.c: deferred console */

/*
 * perf.c (performance session): timestamps since RST and drawing-path
 * profile.  perfnowus() returns 0 if the SYSTIMER does not count (QEMU),
 * and nothing else changes behaviour.
 */
uvlong	perfnowus(void);
void	perfmark(char*);
void	perfdump(void);
void	perfdraw(int, ulong, ulong, long, int);

/* xalloc.c: free bytes per memory bank (baseline metrics) */
void	xbankfree(ulong*, ulong*);

/* main.c: allocator use of the internal SRAM and of the PSRAM, in bytes,
 * and the /dev/memstat text built from it (devsensors.c, beat.c) */
void	memstat(ulong*, ulong*, ulong*, ulong*);
int	memstatstr(char*, int);
char*	kernversion(void);

/* os/port/dis.c: time the Dis VM spent with no runnable prog (baseline) */
extern uvlong	disidleus;
/* CPU accounting (clock.c, proc.c procstat; /dev/kprocs) */
extern uvlong	cpuidleus, cpusleepus;
void	cpuin(Proc*);
void	cpuout(Proc*);
int	cpubusy(uvlong*, uvlong*);
char*	procstat(char*, char*);

/* klog.c: kernel console ring (/dev/log, see devsensors.c) */
void	klogputs(char*, int);
long	klogread(Chan*, void*, long, vlong);
long	klogwrite(void*, long);
void	klogclear(void);
ulong	klogstart(void);
void	klogconsole(int);
int	klogstat(char*, int);
void	timeoutlog(char*, ulong, int);	/* capped wait hit its cap */

/* wifi/: WiFi shim (round 71) -- vtable, symbols and boot test */
void	wifishiminit(void);
void	wifi_afterboot(void);
void	wifi_prof_tick(Ureg*);
void	wifi_prof_start(void);
void	wifi_prof_stop(void);
extern	int	wifi_prof_on;
void	wifi_osi_log(char*, ...);
extern	int	wifi_osi_lastslot;

/* wintest.c: synthetic window overflow/underflow test (WINTEST=1) */
int	wintestrun(void);
void	wintestkproc(void*);
extern	int	wintestfail;

void	watchdog(void);
void	faultregs(ulong, ulong, ulong*);
void	kproctramp(void);
extern void (*screenputs)(char*, int);

/*
 * i2c.c: bit-bang on the Sticky's two buses.  The lock is per bus, inside
 * the driver; the sensor drivers only pick the index (I2CSENS) and the
 * register size (1 byte for most, 2 for the GT911).
 */
enum {
	I2CSENS,	/* SCL=GPIO0 SDA=GPIO1: SHT40/PCF8563/LSM6DS3TR-C */
	I2CTOUCH,	/* SCL=GPIO2 SDA=GPIO3: GT911 */
	Ni2cbus,
};
/* i2c return codes (0 = ok; see the §65 hardening in i2c.c) */
enum {
	I2COK		= 0,
	I2CERR		= -1,	/* NACK / protocol error (chip absent) */
	I2CTMO		= -2,	/* time cap exceeded (bus stuck) */
	I2CDATA		= -3,	/* the chip answered but the content makes no sense */
};
int	i2cinit(void);
int	i2cprobe(int, int);
int	i2cread(int, int, int, int, void*, int);
int	i2cwrite(int, int, int, int, void*, int);
void	i2cbusreset(int);
void	i2cslow(int, int);
void	i2cstretch(int, int);
void	i2cscan(void);
char*	i2cscanstr(void);
void	i2cpinconf(int, int, int);
void	i2cpinset(int, int);
int	i2cpinread(int);
ulong	i2ctmo(int);			/* timeouts acumulados por barramento */
int	i2cdead(int, int);		/* 1 = endereco desativado */
void	i2crevive(int);			/* re-arms the disabled table */
char*	i2cstatstr(char*, int);		/* summary for /dev/i2cctl and the beat */

/*
 * devfault.c: failures made on purpose, /dev/faultctl.  In an image without
 * FAULTTEST=1 there is none, and what asks for them compiles to nothing.
 */
enum {
	/* the operations that are counted */
	FaultI2c,
	FaultProg,
	FaultErase,
	FaultRead,
	FaultStep,
	FaultChip,
	NFaultclass,
};
enum {
	/* what the driver acts out; 0 = nothing */
	FaultNack	= 1,
	FaultTimeout,
	FaultWritefail,
	FaultWritelost,
	FaultWritebit,
	FaultErasefail,
	FaultEraselost,
	FaultReadfail,
	FaultReadbit,
	FaultError,
	FaultHold,
	FaultReject,
	FaultWoke,
};
enum {
	/* the steps of a light sleep that can fail (faultstep) */
	StepAsked	= 1,	/* its turn, nothing stopped yet */
	StepDevoff,		/* before each device of sleephook stops */
	StepBoard,		/* those stopped; the touch and the panel not */
	StepTouchoff,		/* the touch too */
	StepPaneloff,		/* the panel's bus is held, its power still on */
	StepQuiet,		/* everything stopped */
	StepProc,		/* the process of a device starts (kprocsure) */
};
#ifdef FAULTTEST
int	faultop(int, ulong);
void	faultstep(int);
#else
#define	faultop(class, addr)	0
#define	faultstep(step)
#endif

/*
 * pdm.c: PDM microphone on I2S0 + GDMA, 16 kHz 16-bit mono PCM (boards
 * that define BOARD_MIC_CLK/DATA/EN link it)
 */
void	pdmopen(void);
void	pdmclose(void);
long	pdmread(void*, long);
char*	pdmstat(char*, char*);
void	pdmctl(char*);

/* rtc.c (PCF8563, 0x51), th.c (SHT40, 0x44), imu.c (LSM6DS3TR-C, 0x6a) */
int	rtcinit(void);
int	rtcread(int*, int*, int*, int*, int*, int*, int*);
int	rtcset(int, int, int, int, int, int);
int	rtcstr(char*, int);
int	rtcsetclock(void);
int	thinit(void);
int	thread(int*, int*);
int	thstr(char*, int);
int	imuinit(void);
int	imuread(int*, int*, int*, int*, int*, int*);
int	imustr(char*, int);
int	buzzerinit(void);
int	beep(int, int);
int	buzzerlast(int*, int*);
int	beepsoft(int, int);
void	spibuslock(void);
void	spibusunlock(void);
char*	buzzermode(void);
int	buzzersetmode(char*);
int	sensorsinit(void);
extern int	rtcok, thok, imuok;
enum { Srtc, Sth, Simu };
int	sensorready(int);	/* probes again, with a backoff, one that is missing */
void	sensorlost(int);

/*
 * bq27220.c: BQ27220 fuel gauge at 0x55 (I2C0, GPIO0/1).  One read fills
 * Bq27220; `charge` points to a string literal (charging, discharging,
 * full, idle) and must not be freed.  /dev/battery (devsensors.c) uses
 * bq27220fullstr(); Mesa reads that file.
 */
typedef struct Bq27220 Bq27220;
struct Bq27220 {
	int	mv;		/* tensao, mV */
	int	ma;		/* corrente, mA (positiva = carregando) */
	int	pct;		/* state of charge, % */
	int	remmah;		/* capacidade restante, mAh */
	int	fullmah;	/* capacidade cheia, mAh */
	int	designmah;	/* design capacity, mAh */
	int	tempc10;	/* temperatura, 0,1 C */
	uint	flags;		/* BATTERY_STATUS cru */
	char	*charge;	/* charging | discharging | full | idle */
};
int	bq27220init(void);
int	bq27220read(Bq27220*);
int	batreading(Bq27220*);			/* power.c */
void	bqtestset(char*);			/* BQTEST images only */
int	bq27220last(Bq27220*, ulong);
char*	bqchargestr(Bq27220*);
char*	bq27220str(char*, int);
void	bqbeat(void);
char*	bq27220fullstr(char*, int);
extern int	bqok;
extern int	bqpct;		/* last state of charge (%, -1 = unknown) */

/*
 * profile.c: energy profile (saver / balanced / performance) and the
 * knobs it really changes -- CPU (80/160/240 MHz), beat period, touch
 * wake interval and epd silence window.  /dev/power (devsensors.c) reads
 * profstr() and passes writes to profctl(); sysinit writes the saved
 * profile (/data/config) at boot.  See docs/power-profiles.md.
 */
enum {
	ProfEco,	/* saver */
	ProfBal,	/* balanced */
	ProfPerf,	/* performance */
	Nprof,
};
int	profinit(void);			/* apply the default profile (ProfBal) */
int	profset(char*);			/* "saver" | "balanced" | "performance" */
char*	profctl(char*);			/* one /dev/power command; nil or the error */
char*	profnth(int);			/* name of profile n */
int	profidx(char*);			/* index of the name, -1 if it does not exist */
char*	profstr(char*, int);		/* profile=... cpu=... beat=... ... */
extern int	powprofile;
int	profwifips(void);		/* 1 = wifi modem sleep wanted (not performance) */
extern void	(*wifipshook)(int);	/* set by the wifi driver */


void	kprocreturn(void*);	/* kproctramp: a kproc returned (bug; parks it) */

#define	waserror()	(up->nerrlab++, setlabel(&up->errlab[up->nerrlab-1]))
/*
 * The PC the current function will return to, i.e. its caller.  A macro,
 * as in os/pc/fns.h: as a function, __builtin_return_address(0) would
 * answer the caller of getcallerpc itself (a point inside qlock, malloc,
 * ...) instead of the caller of the function that asks.
 */
#define	getcallerpc(x)	((ulong)__builtin_return_address(0))
void	idlehands(void);	/* clock.c: waiti until the next interrupt (IDLEWAIT) */
#define	coherence()	/* single core, cache is coherent with itself */
#define	cycles()	(0)
#define	procrestore(p)	USED(p)
#define	procsave(p)	USED(p)
int	faultrecprint(void);
/* health.c: watchdog, crash record, safe boot (docs/health.md) */
enum {
	CrashPanic,
	CrashTrap,		/* exception with a register frame (trap.c) */
	CrashVector,		/* levels 2..7, double exception (intr.c) */
	CrashSched,		/* nobody made progress */
	CrashVm,		/* the Dis VM did not */
	CrashReset,		/* the watchdog, with no code left running */
};
void	healthboot(void);
void	healthinit(void);
void	healthstart(void);
void	healthtick(Ureg*);
void	healthrun(void);
void	healthprogress(void);
/* port/lockstat.c: processes that wait for each other */
typedef struct Lockstat Lockstat;
extern ulong	ndeadlock;
Lockstat*	lockstatalloc(void);
char*	lockstatstr(Lockstat*, char*, char*);
void	lockwatch(void);
int	nqlocked(void);
void	healthop(char*);
void	healthages(ulong*, ulong*);
int	iscode(ulong);
ulong	excmoff(void);			/* intr.c */
void	crashrecord(int, ulong, ulong, ulong, ulong, ulong*, char*);
void	crashreset(void);
void	hardreset(void);
char*	resetname(int);
ulong	stackfree(Proc*);
extern	int	safeboot, radioskip, radioinit, lastbad;
int	resetcause(void);		/* profile.c */
void	rwdtarm(ulong);			/* ota.c: the RTC watchdog, seconds */
void	rwdtoff(void);
int	otaontrial(void);
extern	int	faultrecseen, *faultslot, *faultprofn, faultprofsz;
extern	ulong	*faultprofbuf;
/* monitor.c, opened by uart.c */
void	monitor(Ureg*);
int	uartpollc(void);
/* jitmem.c */
int	isjitmem(void*);
void*	jitexec(void*, ulong);
void*	jitdata(void*);
ulong	jitibus(void*);
void	jittest(void);
void	poolfaulttest(void);
