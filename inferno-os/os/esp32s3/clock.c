/*
 * Kernel clock: SoC SYSTIMER (UNIT0) + level-1 interrupt.
 *
 * Until round 69 this file was only time reading: the SYSTIMER already
 * counted (epd.c has used UNIT0 as a chronometer since §61), but nothing
 * called checkalarms()/hzclock(), so `sys->sleep' never returned and the
 * kernel had no preemption.  Now UNIT0's COMP0 is a PERIODIC alarm of
 * 1/HZ (10 ms) that enters through a level-1 CPU line (line 1, see
 * intr.c) and does what the other Inferno ports do in the clock handler:
 *
 *   m->ticks++            -- the base of Sys->millisec, /dev/time and
 *                            tsleep's tfn() (proc.c)
 *   checkalarms()         -- wakes whoever expired in tsleep (port/alarm.c)
 *   clock0link            -- periodic callbacks (dis.c/random.c)
 *
 * The period is hardware (TARGET0_PERIOD_MODE): there is no reload in the
 * handler, so a slow handler does not lose the beat -- the pending
 * accumulates and the next ISR pays the debt (counted in clocklost).
 *
 * Why not the core's CCOMPARE (TIMER_HZ in mem.h): Xtensa's CCOMPARE0 is
 * the core timer that IDF uses for the FreeRTOS tick; the SYSTIMER is the
 * clock this port already uses for measurement (epd/beat) and the same one
 * the WiFi blob's esp_timer uses.  One counter for everything.
 *
 * Preemption: enabled by CLOCKPREEMPT (default 0 in this round; see
 * docs/port-plan.md §69).  When enabled, sched() is only called if
 * WINDOWBASE==0 -- with a rotated window (inside a callx8 to ROM)
 * Inferno's setlabel/gotolabel does not save WINDOWBASE and switching
 * process there would corrupt the registers.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

enum {
	CCOMPARE0	= 0x60023000 + 0x48,	/* SYSTIMER CCOMPARE0 (not used) */

	/* SYSTIMER (soc/esp32s3/register/soc/systimer_struct.h) */
	SYSTIMER	= 0x60023000,
	STCONF		= 0x00,		/* CLK_EN[31] UNIT0_WORK_EN[30] T0_WORK_EN[24] */
	STUNIT0_OP	= 0x04,		/* UPDATE[30] -> VALUE_VALID[29] */
	STTARGET0_LO	= 0x20,
	STTARGET0_HI	= 0x1c,
	STTARGET0_CONF	= 0x34,		/* PERIOD[25:0] PERIOD_MODE[30] UNIT_SEL[31] */
	STUNIT0_VALUE_HI = 0x40,
	STUNIT0_VALUE_LO = 0x44,
	STCOMP0_LOAD	= 0x50,		/* pulse: apply the target */
	STINT_ENA	= 0x64,
	STINT_CLR	= 0x6c,
	STINT_ST	= 0x70,

	STCLK_EN	= 1UL<<31,
	STUNIT0_WORK_EN	= 1UL<<30,
	STTARGET0_WORK_EN = 1UL<<24,
	STUPDATE	= 1UL<<30,
	STVALID		= 1UL<<29,
	STPERIOD_MODE	= 1UL<<30,
	STTICKHZ	= 16000000,	/* XTAL 40 MHz / 2.5 (IDF systimer.c) */
	STTICKUS	= 16,		/* ticks por microssegundo */

	ETS_SYSTIMER0	= 57,		/* ETS_SYSTIMER_TARGET0_INTR_SOURCE */
	ClockCpuInt	= 1,		/* CPU line (level 1, free) */
};

/*
 * CPU clock.  The kernel boots at 80 MHz (the IDF bootloader leaves
 * SOC_CLK at PLL/6; see `psram: clk core=80' at boot).  The S3 does 160
 * and 240 MHz and the only thing that changes with it is the MSPI clock
 * (SPI0/1, where flash and PSRAM live): that is why cpuset() rescales the
 * MSPI dividers BEFORE changing the frequency, keeping flash at 80 MHz and
 * PSRAM at 40 MHz (the two things that cannot change pace without
 * dummy-cycle re-tuning).  APB (UART) stays at 80 MHz; the epd.c SYSTIMER
 * does not depend on it either.
 *
 * 240 MHz is left out: IDF also touches the analog dbias via REGI2C
 * (g_*_dbias_pvt_240m, calibrated from efuse at boot) and without that the
 * voltage margin is not guaranteed.
 */
enum {
	SYSTEMBASE	= 0x600C0000,
	CPU_PER_CONF	= 0x10,		/* SYSTEM_CPUPERIOD_SEL [1:0] */
	SYSCLK_CONF	= 0x60,		/* SYSTEM_SOC_CLK_SEL [11:10] */
	SPI0BASE	= 0x60003000,	/* MSPI cache (flash+psram) */
	SPI1BASE	= 0x60002000,	/* MSPI comandos */
	MSPI_CORE_CLK_SEL = 0xEC,	/* 0=80 1=120 2=160 3=240 MHz */
	RTCBASE		= 0x60008000,
	RTC_DATE	= 0x1FC,	/* RTC_CNTL_DATE: LDO slaves [18:13] */
	MSPI_CLOCK	= 0x14,		/* flash divider (SPI1) */
	MSPI_SRAMCLK	= 0x50,		/* PSRAM divider (SPI0) */
	CLKCNT_N_S	= 12,
	CLKCNT_H_S	= 6,
	CLKCNT_L_S	= 0,
	CLK_EQU_SYSCLK	= 1UL<<31,
};

int clockmhz = 80;

/* ------------------------------------------------------------------ */
/* clock state */

typedef struct Clock0link Clock0link;
struct Clock0link {
	void		(*f)(void);
	Clock0link	*link;
};

static Clock0link *clock0link;
static Lock	clock0lock;

int	clockpreempt;		/* preemption on tick (0 = only wake alarms) */
int	clockirqtrace;		/* prints `irq: N' once per second */
ulong	clockirqs;		/* clock ISRs since boot */

/*
 * Hang finder (WiFi bring-up): wdtarm() starts the TIMG0 MWDT with a
 * ~2 s system-reset stage; every clock tick feeds it.  If the CPU stops
 * taking clock interrupts (spinning with interrupts masked) the chip
 * resets and the ROM banner prints "Saved PC" of the stuck CPU.
 */
enum {
	TIMG0		= 0x6001F000,
	WDTCONFIG0	= 0x48,
	WDTCONFIG1	= 0x4C,
	WDTCONFIG2	= 0x50,
	WDTFEED		= 0x60,
	WDTWPROTECT	= 0x64,
	WDTKEY		= 0x50D83AA1,
};
#define TG(o)	(*(volatile ulong*)(TIMG0 + (o)))
static int wdton;

void
wdtarm(void)
{
	TG(WDTWPROTECT) = WDTKEY;
	TG(WDTCONFIG0) = 0;
	TG(WDTCONFIG1) = 40000UL << 16;		/* 80 MHz / 40000: 0.5 ms a tick */
	TG(WDTCONFIG2) = 4000;			/* stage 0 after ~2 s */
	TG(WDTFEED) = 1;
	TG(WDTCONFIG0) = (1UL<<31) | (3UL<<29) | (7UL<<18) | (7UL<<15);	/* EN, stage0 = reset system */
	TG(WDTCONFIG0) |= 1UL<<22;		/* conf_update_en */
	TG(WDTWPROTECT) = 0;
	wdton = 1;
}

static void
wdtfeed(void)
{
	TG(WDTWPROTECT) = WDTKEY;
	TG(WDTFEED) = 1;
	TG(WDTWPROTECT) = 0;
}
ulong	clocklost;		/* ticks that arrived late (accumulated pending) */
ulong	clockps0;		/* PS at first initialisation (WOE/INTLEVEL) */
int	clockok;		/* alarme armado */
static ulong clocklastcount;	/* UNIT0 value at the previous ISR */

static ulong
streg(int off)
{
	return *(volatile ulong*)(SYSTIMER+off);
}

static void
stset(int off, ulong v)
{
	*(volatile ulong*)(SYSTIMER+off) = v;
}

/*
 * Read UNIT0 (52 bits) by freezing the value in UNIT0_VALUE_HI/LO.
 * Without the snapshot in UNIT0_OP the value registers do not change
 * (that is what §61.1 found on silicon).
 */
static uvlong
stread(void)
{
	volatile ulong *op;
	int i;
	uvlong hi;

	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			break;
	hi = streg(STUNIT0_VALUE_HI) & 0xfffff;
	return (hi << 32) | streg(STUNIT0_VALUE_LO);
}

/* time in microseconds since boot (32-bit wrap ~71 min) */
ulong
clockus(void)
{
	return stread() / STTICKUS;
}

/* ------------------------------------------------------------------ */
/* periodic callbacks (the other ports' addclock0link) */

Timer*
addclock0link(void (*f)(void), int ms)
{
	Clock0link *lp;

	USED(ms);			/* called on every tick, as in js/pxa */
	lp = malloc(sizeof(Clock0link));
	if(lp == nil){
		print("addclock0link: sem memoria\n");
		return nil;
	}
	lp->f = f;
	ilock(&clock0lock);
	lp->link = clock0link;
	clock0link = lp;
	iunlock(&clock0lock);
	return nil;
}

static ulong
windowbase(void)
{
	ulong v;

	asm volatile("rsr %0, windowbase" : "=r"(v));
	return v;
}

/* ------------------------------------------------------------------ */
/*
 * Tick handler (level 1).  Called by intrdispatch with PS.INTLEVEL=1 and
 * EXCM=0; it must not call print() (the interrupted code may hold
 * fmtlock) nor sleep.
 */
/* a process may be preempted only in call0 at rest: inside a windowed
 * chain (the WiFi blob) the switch would lose the windows.  With WIFI the
 * test also covers a chain that wrapped back to WINDOWBASE 0. */
static int
windowrest(void)
{
#ifdef WIFI
	extern int wifi_win_active(void);

	return windowbase() == 0 && !wifi_win_active();
#else
	return windowbase() == 0;
#endif
}

void
clockintr(Ureg *ur, void *arg)
{
	Clock0link *lp;
	uvlong now;
	ulong d;

	USED(arg);
	/* the pending belongs to COMP0 itself: clear it before anything else */
	stset(STINT_CLR, 1);
	clockirqs++;
	if(wdton)
		wdtfeed();

	/* delay: if the counter moved more than one period, the pending
	 * accumulated (slow handler or masked interrupt).  The first ISR
	 * only sets the reference: between arming the alarm (at boot, with
	 * the kernel masked) and the first process enabling interrupts,
	 * several periods pass, and that is not "loss". */
	now = stread();
	d = now / (STTICKHZ/HZ);
	if(clockirqs == 1)
		clocklastcount = d;
	else if(d > clocklastcount + 1)
		clocklost += d - clocklastcount - 1;
	clocklastcount = d;

	m->ticks++;
	if(m->proc != nil)
		m->proc->pc = ur->pc;
#ifdef WIFI
	if(wifi_prof_on)		/* WIFIPROF: raw PC ring (round 79) */
		wifi_prof_tick(ur);
#endif

	checkalarms();

	if(canlock(&clock0lock)){
		for(lp = clock0link; lp != nil; lp = lp->link)
			if(lp->f != nil)
				lp->f();
		unlock(&clock0lock);
	}

	/*
	 * Preemption: only with the window at rest.  sched() from here runs
	 * the scheduler on the Mach stack and returns the process into this
	 * handler (the ISR return finishes the context afterwards).
	 */
	if(clockpreempt && up != nil && up->state == Running && anyready()
	&& windowrest()){
		sched();
		/* sched() returns with spllo(); trap.S's rfe restores the
		 * interrupted PS anyway. */
	}

	if(clockirqtrace && (m->ticks % HZ) == 0){
		intrputs("\nirq: ");
		intrdecputs(clockirqs);
		intrputs(" t=");
		intrdecputs(m->ticks);
		if(clocklost)
			intrputs(" lost");
		intrputs("\n");
	}
}

/* ------------------------------------------------------------------ */
/*
 * Arm the SYSTIMER: UNIT0 at 16 MHz, COMP0 in period mode of 1/HZ,
 * interrupt on CPU line 1.  It runs with interrupts masked (main does
 * splhi), so nothing fires before the kernel is up.
 */
void
clockinit(void)
{
	ulong conf;

	clockps0 = intrgetps();
	m->ticks = 0;
	clockirqs = 0;
	clocklost = 0;
	clocklastcount = 0;

	/*
	 * ORDER MATTERS.  The S3 matrix is combinational in silicon, but the
	 * QEMU model (9.2.2) only delivers the line when the peripheral
	 * raises the IRQ -- it does not re-evaluate when _MAP changes.  If
	 * the alarm fires before intrroute(), the line never reaches QEMU's
	 * INTENABLE.  Routing/installing the handler BEFORE arming the
	 * comparator fixes both and is the order IDF uses.
	 */
	if(intrroute(ETS_SYSTIMER0, ClockCpuInt) < 0)
		print("clock: intrroute falhou\n");
	intrenable(ClockCpuInt, clockintr, nil, 0);

	/* 1. disarm the comparator and the SYSTIMER interrupt and clear pending */
	conf = streg(STCONF);
	stset(STCONF, (conf | STCLK_EN | STUNIT0_WORK_EN) & ~STTARGET0_WORK_EN);
	stset(STINT_ENA, 0);
	stset(STINT_CLR, 1);

	/* 2. set period mode and apply (comparator disarmed) */
	stset(STTARGET0_CONF, (STTICKHZ/HZ) | STPERIOD_MODE);
	stset(STCOMP0_LOAD, 1);

	/* 3. arm: comparator first, then its interrupt */
	stset(STCONF, conf | STCLK_EN | STUNIT0_WORK_EN | STTARGET0_WORK_EN);
	stset(STINT_ENA, 1);

	clocklastcount = stread() / (STTICKHZ/HZ);
	clockok = 1;

#ifdef IRQTEST
	clockirqtrace = 1;
#endif
#ifdef CLOCKPREEMPT
	clockpreempt = 1;
#endif
}

void
clockcheck(void)
{
}

/*
 * Control via /dev/i2cctl (devsensors.c):
 *   echo irq on    enables `irq: N' on the console (one line per second)
 *   echo irq off   disables it
 *   echo irq stats summary of the tick/interrupt
 */
void
clocksettrace(int on)
{
	clockirqtrace = on;
	print("clock: traco de irq %s\n", on ? "ligado" : "desligado");
}

char*
clockstatstr(char *buf, int n)
{
	snprint(buf, n, "clock: ticks=%lud irqs=%lud lost=%lud preempt=%d "
		"trace=%d ps=%p intenable=%p pending=%p spurious=%lud stuck=%lud\n",
		m->ticks, clockirqs, clocklost, clockpreempt, clockirqtrace,
		clockps0, intrgetenable(), intrgetpending(), intrspurious, intrstuck);
	return buf;
}

/*
 * Interrupt-path diagnostics (runs with the kernel masked, at boot): wait
 * two periods and show whether the SYSTIMER raised the pending, whether it
 * reached INTENABLE and on which matrix line it was routed.  It separates
 * "the alarm does not fire" from "the vector/dispatcher does not run".
 */
void
clockdiag(void)
{
	ulong t0, t1;

	t0 = clockus();
	delay(3*(1000/HZ) + 5);
	t1 = clockus();
	print("clockdiag: %lud us (esperado ~%lud) st_st=%p ena=%p route=%d "
		"intr=%p intenable=%p ticks=%lud intsw=%p\n",
		t1 - t0, 3*(1000/HZ)*1000 + 5000,
		streg(STINT_ST), streg(STINT_ENA), intrgetroute(ETS_SYSTIMER0),
		intrgetpending(), intrgetenable(), m->ticks, intrswtest(2));
}

void
setdiv(ulong base, int off, int mhz, int core)
{
	ulong v;
	int div;

	div = core/mhz;
	if(div < 1)
		div = 1;
	if(div == 1)
		v = CLK_EQU_SYSCLK;
	else
		v = ((ulong)(div-1)<<CLKCNT_N_S) |
		    ((ulong)(div/2 - 1)<<CLKCNT_H_S) |
		    ((ulong)(div-1)<<CLKCNT_L_S);
	*(volatile ulong*)(base+off) = v;
}

/*
 * Change the CPU frequency between 80 and 160 MHz (the only two values
 * this port supports).  The MSPI (SPI0/1, where flash and PSRAM live) has
 * its own clock, selected by SPI_MEM_CORE_CLK_SEL from the PLL -- it does
 * NOT follow the CPU (see spimem_flash_ll_get_source_freq_mhz in IDF).  So
 * it is not touched: flash stays at 80 MHz and PSRAM at 40, and the switch
 * can be made with code running from IROM.
 *
 * What IDF does extra for 160 MHz: open the LDO slaves
 * (RTC_CNTL_SLAVE_PD = 0x7>>2) and, only for 240, touch the analog dbias
 * via REGI2C (hence 240 stays out).  APB remains at 80 MHz, so the UART
 * does not change; delay()/microdelay() rescale by clockmhz.
 *
 * Round 83: it became BIDIRECTIONAL because the "economico" energy profile
 * must really go down to 80 MHz (before it only went up, and the image
 * came out with `CPUMHZ=1`, which fell into `mhz != 160` and did nothing
 * -- silicon ran at 80 with the knob "on").  The period selector is
 * CPU_PERIOD_SEL: 0 = PLL/6 = 80 MHz, 1 = PLL/3 = 160 MHz (the PLL is 480
 * MHz); the 80 MHz fractional divider stays at the boot value, which
 * clockdump shows (`period=0`).  SOC_CLK and LDO stay open at both
 * frequencies -- going down turns nothing off, it only changes the
 * divider.
 */
void
cpuset(int mhz)
{
	volatile ulong *per, *sys, *rtc;
	ulong v, sel;
	int old;

	if(mhz != 160 && mhz != 80)
		return;
	if(clockmhz == mhz)
		return;
	per = (volatile ulong*)(SYSTEMBASE+CPU_PER_CONF);
	sys = (volatile ulong*)(SYSTEMBASE+SYSCLK_CONF);
	rtc = (volatile ulong*)(RTCBASE+RTC_DATE);	/* LDO slaves [18:13] */
	if(mhz == 160){
		v = *rtc;
		*rtc = (v & ~(0x3FUL<<13)) | (1UL<<13);
	}
	*sys = (*sys & ~(3UL<<10)) | (1UL<<10);		/* SOC_CLK = PLL */
	sel = (mhz == 160) ? 1 : 0;			/* PLL/3 ou PLL/6 */
	old = clockmhz;
	*per = (*per & ~3UL) | sel;
	clockmhz = mhz;
	print("cpu: %d -> %d MHz (period=%lud, LDO=%lud, MSPI intocado)\n",
		old, mhz, sel, (*rtc >> 13) & 0x3F);
}

/*
 * Clock diagnostics (read only): how fast the CPU is running, where
 * SOC_CLK comes from and at what pace flash and PSRAM ended up.  It helps
 * decide whether raising the CPU (cpuset) is worth it and check that the
 * MSPI did not change pace with it.
 */
void
clockdump(void)
{
	ulong per, sys, mspi, s0clk, s0sclk, s1clk;
	static char *src[] = { "xtal", "pll", "rcfast", "?" };
	int mhz;

	per = *(volatile ulong*)(SYSTEMBASE+CPU_PER_CONF);
	sys = *(volatile ulong*)(SYSTEMBASE+SYSCLK_CONF);
	mspi = *(volatile ulong*)(SPI0BASE+MSPI_CORE_CLK_SEL) & 3;
	s0clk = *(volatile ulong*)(SPI0BASE+MSPI_CLOCK);
	s0sclk = *(volatile ulong*)(SPI0BASE+MSPI_SRAMCLK);
	s1clk = *(volatile ulong*)(SPI1BASE+MSPI_CLOCK);
	mhz = clockmhz;
	print("cpu: %d MHz clksel=%s period=%lud mspi_core=%lud MHz "
		"spi0clk=%lud spi0sclk=%lud spi1clk=%lud (ldo=%lud)\n",
		mhz, src[(sys>>10)&3], per&3,
		(mspi == 0) ? 80 : (mspi == 1) ? 120 : (mspi == 2) ? 160 : 240,
		s0clk, s0sclk, s1clk,
		(*(volatile ulong*)(0x60008000+0x1FC) >> 13) & 0x3F);
	print("clock: ps=%p (INTLEVEL=%lud EXCM=%d WOE=%d UM=%d) "
		"%s HZ=%d int=%d systimer ps=%p\n",
		clockps0, clockps0&0xf, (clockps0>>4)&1, (clockps0>>18)&1,
		(clockps0>>5)&1, clockok ? "ok" : "off", HZ, ClockCpuInt,
		streg(STCONF));
}

#ifdef CCOUNTDELAY
/*
 * delay() and microdelay() wait on CCOUNT, the CPU cycle counter, which
 * counts at clockmhz.  The old busy loops (below) were calibrated on
 * silicon with the code running from flash through a 16 KB I-cache: once
 * the hot code moved to IRAM and the caches grew, the same iteration count
 * took less time, and every reset pulse, settle time and bus timeout
 * shrank with it.  CCOUNT does not care where the code runs.
 *
 * Note that microdelay(1) is now a real microsecond.  The old loop took
 * ~3.75 us per unit (round 63 measurement, from flash), so the
 * bit-banged I2C and the buzzer run at the speed their constants say
 * (I2CDLY_TOUCH=3 is ~160 kHz, the buzzer at its nominal frequency).
 * `CCOUNTDELAY=0' brings the loops back.
 *
 * The difference is unsigned, so the counter's 32-bit wrap (17.9 s at
 * 240 MHz) is harmless; delay() waits a millisecond at a time so a long
 * wait never gets near it.
 */
static ulong
ccount(void)
{
	ulong c;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(c));
	return c;
}

void
microdelay(int us)
{
	ulong t0, n;

	if(us <= 0)
		return;
	t0 = ccount();
	n = (ulong)us * clockmhz;
	while(ccount() - t0 < n)
		;
}

void
delay(int ms)
{
	while(ms-- > 0)
		microdelay(1000);
}
#else
/*
 * delay(1) = a real 1 ms.  The calibration came from silicon itself
 * (round 63): with 20,000 iterations the loop cost 3.75 ms at 80 MHz
 * (0.1875 us per iteration, ~15 cycles), so "50 units" of reset were
 * 190 ms and the 150 iterations of epd silence were 1.5 s.  5,333
 * iterations per ms.  microdelay stays as it was (3.75 us per unit): it is
 * the pace at which the touch/sensor I2C was validated; recalibrating is
 * another round's business.
 */
void
delay(int ms)
{
	volatile int i;
	int n;

	n = 5333*clockmhz/80;
	while(ms-- > 0)
		for(i = 0; i < n; i++)
			;
}

void
microdelay(int us)
{
	volatile int i;
	int n;

	n = 20*clockmhz/80;
	while(us-- > 0)
		for(i = 0; i < n; i++)
			;
}
#endif

/*
 * Called by runproc() (port/proc.c) at splhi when no process is ready.
 * `waiti 0' lowers PS.INTLEVEL to 0 and stops the core until an
 * interrupt; the handler runs and execution continues here with
 * interrupts enabled, then runproc() looks at the run queues again.
 * Because the wait starts at splhi, an interrupt that arrives between the
 * run-queue check and the waiti is not lost: it is taken as soon as the
 * waiti opens the level.  The 100 Hz SYSTIMER tick bounds the wait, so
 * only wait once clockinit() has armed it.
 */
void
idlehands(void)
{
#ifdef IDLEWAIT
	if(clockok)
		__asm__ __volatile__("waiti 0" ::: "memory");
#endif
}

/*
 * Kernel uptime in ms: this is what /dev/power (energy profile) and card
 * 09 show as "on for".  It comes from the clock ticks (HZ), not from the
 * RTC: the RTC is wall time (it can be set) and uptime is not.  After
 * ~49 days the tick counter still fits in a ulong (10 ms x 4294967296 =
 * 1.3 years), so there is no wrap in real use.
 */
ulong
clockuptimems(void)
{
	return (ulong)m->ticks * (ulong)MS2HZ;
}
