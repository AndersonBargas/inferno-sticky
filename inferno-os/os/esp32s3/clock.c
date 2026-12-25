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
	STUNIT0_LOADHI	= 0x0c,		/* what UNIT0_LOAD puts in the counter */
	STUNIT0_LOADLO	= 0x10,
	STUNIT0_LOAD	= 0x5c,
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
 * 240 MHz also raises the core voltage (dbias, from eFuse): see
 * dbiasup() below.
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
 * The hardware watchdog of normal running: wdtarm() starts the TIMG0 MWDT
 * with a system-reset stage of ms.  healthtick() (health.c) feeds it from
 * the clock tick while the system makes progress; if the CPU stops taking
 * clock interrupts the chip resets, and the ROM banner prints "Saved PC"
 * of the stuck CPU.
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
static int wdton, wdtms;

void
wdtarm(int ms)
{
	TG(WDTWPROTECT) = WDTKEY;
	TG(WDTCONFIG0) = 0;
	TG(WDTCONFIG1) = 40000UL << 16;		/* 80 MHz / 40000: 0.5 ms a tick */
	TG(WDTCONFIG2) = 2*ms;			/* stage 0 */
	TG(WDTFEED) = 1;
	TG(WDTCONFIG0) = (1UL<<31) | (3UL<<29) | (7UL<<18) | (7UL<<15);	/* EN, stage0 = reset system */
	TG(WDTCONFIG0) |= 1UL<<22;		/* conf_update_en */
	TG(WDTWPROTECT) = 0;
	wdton = 1;
	wdtms = ms;
}

void
wdtfeed(void)
{
	TG(WDTWPROTECT) = WDTKEY;
	TG(WDTFEED) = 1;
	TG(WDTWPROTECT) = 0;
}

/*
 * Light sleep (sleep.c): the watchdog must not reset the chip while
 * the CPU is stopped on purpose.  wdtpause returns whether it was on.
 */
int
wdtpause(void)
{
	if(!wdton)
		return 0;
	TG(WDTWPROTECT) = WDTKEY;
	TG(WDTCONFIG0) = 0;
	TG(WDTWPROTECT) = 0;
	wdton = 0;
	return 1;
}

void
wdtresume(int on)
{
	if(on)
		wdtarm(wdtms);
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
	int i, s;
	uvlong v;

	/* one latch for everybody: an interrupt that reads the clock between
	 * HI and LO would leave halves of two different times */
	s = splhi();
	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			break;
	v = (uvlong)(streg(STUNIT0_VALUE_HI) & 0xfffff) << 32;
	v |= streg(STUNIT0_VALUE_LO);
	splx(s);
	return v;
}

/* time in microseconds since boot, 64 bits (the BLE controller's clock) */
uvlong
clockus64(void)
{
	return stread() / STTICKUS;
}

/* time in microseconds since boot (32-bit wrap ~71 min) */
ulong
clockus(void)
{
	return stread() / STTICKUS;
}

/* the raw SYSTIMER UNIT0 count, 16 MHz (sleep.c calibrates against it) */
uvlong
clockst(void)
{
	return stread();
}

/*
 * The tick did not run for us (a light sleep, the monitor): add them to
 * m->ticks -- the base of Sys->millisec, /dev/time and every tsleep -- and
 * take the SYSTIMER as the new reference of the loss counter, which would
 * otherwise count them as lost ticks.  Called at splhi.  The remainder
 * below one tick is kept for the next time.
 */
void
clockskip(uvlong us)
{
	static uvlong rem;

	us += rem;
	m->ticks += (ulong)(us / (1000000/HZ));
	rem = us % (1000000/HZ);
	clocklastcount = stread() / (STTICKHZ/HZ);
}

/* after a light sleep (sleep.c) */
void
clockadvance(uvlong us)
{
	cpusleepus += us;
	clockskip(us);
}

#ifdef FAULTTEST
/*
 * Clocks near the end of their range (scripts/clocktest-qemu.py, never in
 * a release).  QEMU's command line leaves four words in RTC slow memory,
 * which the ROM and the boot loader do not touch:
 *
 *	Presetmagic, m->ticks, the SYSTIMER in us (64 bits)
 *
 * and the kernel starts from there instead of 0, so a counter that takes
 * weeks to go round does it a minute after boot.
 */
enum {
	PRESET		= 0x50001FF0,
	Presetmagic	= 0x4B434C43,
};

static void
stload(uvlong v)
{
	stset(STUNIT0_LOADHI, (ulong)(v >> 32) & 0xfffff);
	stset(STUNIT0_LOADLO, (ulong)v);
	stset(STUNIT0_LOAD, 1);
}

/* first thing in main: before anybody reads the SYSTIMER */
void
clockpreset(void)
{
	volatile ulong *w = (ulong*)PRESET;

	if(w[0] != Presetmagic)
		return;
	stset(STCONF, streg(STCONF) | STCLK_EN | STUNIT0_WORK_EN);
	stload(((uvlong)w[3]<<32 | w[2]) * STTICKUS);
}

static void
tickspreset(void)
{
	volatile ulong *w = (ulong*)PRESET;

	if(w[0] != Presetmagic)
		return;
	m->ticks = w[1];
	print("clock: preset ticks=%lud us=%llud\n", m->ticks, clockus64());
}

/*
 * Every clock goes secs ahead at once, as after a light sleep in which
 * the SYSTIMER counted: what was stamped before is that much older.
 */
void
clockjump(ulong secs)
{
	int s;

	s = splhi();
	stload(stread() + (uvlong)secs*STTICKHZ);
	clockadvance((uvlong)secs*1000000);
	splx(s);
}
#endif

/* ------------------------------------------------------------------ */
/* periodic callbacks (the other ports' addclock0link) */

Timer*
addclock0link(void (*f)(void), int ms)
{
	Clock0link *lp;

	USED(ms);			/* called on every tick, as in js/pxa */
	lp = malloc(sizeof(Clock0link));
	if(lp == nil){
		print("addclock0link: out of memory\n");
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

#ifdef FAULTTEST
extern void	(*volatile tickhook)(void);	/* port/faulttest.c */
int	tickopen;		/* ticks that came out of the alarms with interrupts on */
#endif

void
clockintr(Ureg *ur, void *arg)
{
	extern int nopreempt;	/* port/taslock.c */
	Clock0link *lp;
	Proc *p;
	int held;
	uvlong now;
	ulong d;

	USED(arg);
	/* the pending belongs to COMP0 itself: clear it before anything else */
	stset(STINT_CLR, 1);
	clockirqs++;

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
	stackcheck(m->proc);
#ifdef FAULTTEST
	if(tickhook != nil)
		tickhook();
#endif
#ifdef WIFI
	if(wifi_prof_on)		/* WIFIPROF: raw PC ring (round 79) */
		wifi_prof_tick(ur);
#endif

	/*
	 * The alarms ready processes, and the unlock() after that would
	 * switch to one of higher priority right there: the rest of this
	 * handler would run later, with interrupts on (sched() returns so),
	 * under other ticks.  healthtick() then compared a count from before
	 * them with one from after, saw 2^32 ticks without progress and reset
	 * the machine.  So the switch waits for the end of the handler.
	 */
	held = nopreempt;
	nopreempt = 1;
	checkalarms();
#ifdef FAULTTEST
	if(islo())
		tickopen++;
#endif
	healthtick(ur);

	if(canlock(&clock0lock)){
		for(lp = clock0link; lp != nil; lp = lp->link)
			if(lp->f != nil)
				lp->f();
		unlock(&clock0lock);
	}
	nopreempt = held;

	/*
	 * Preemption, by a process of higher priority or, in turns, of the
	 * same one; the second only with the window at rest.  sched() from
	 * here runs the scheduler on the Mach stack and returns the process
	 * into this handler (the ISR return finishes the context afterwards).
	 * It comes back with interrupts on, so a tick can nest here;
	 * preempted keeps that one from switching again, which would pile
	 * up trap frames on this stack.
	 */
	if(up != nil && up->state == Running && !up->preempted
	&& (!held && anyhigher() || clockpreempt && anyready() && windowrest())){
		p = up;
		p->preempted = 1;
		sched();
		splhi();	/* trap.S's rfe restores the interrupted PS */
		p->preempted = 0;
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
		print("clock: intrroute failed\n");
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
#ifdef FAULTTEST
	tickspreset();
#endif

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
	print("clock: irq trace %s\n", on ? "on" : "off");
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
	print("clockdiag: %lud us (expected ~%lud) st_st=%p ena=%p route=%d "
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
 * Core voltage for 240 MHz.
 *
 * IDF raises the digital and RTC LDO outputs ("dbias") before it lets the
 * CPU run at 240 MHz, and puts them back when it leaves (rtc_clk.c,
 * rtc_clk_cpu_freq_to_pll_mhz).  The values are per chip: rtc_init.c
 * (rtc_set_stored_dbias) computes them from calibration data burnt in
 * eFuse BLOCK1 at the factory -- the dbias that made 240 MHz pass the PVT
 * scan (DIG_DBIAS_HVT), the slopes of the two LDOs (K_RTC_LDO, K_DIG_LDO)
 * and their voltage at dbias 20 (V_RTC_DBIAS20, V_DIG_DBIAS20).  Chips
 * without that data (block version < 1.1) use IDF's defaults, 28 for
 * both (about 1.2 V).
 *
 * This kernel never runs rtc_init, so at 80 and 160 MHz the LDOs stay
 * where the ROM left them (that is what every round so far validated).
 * dbiasup() saves those values, writes the 240 MHz ones and waits 40 us;
 * dbiasdown() restores the saved values.  The regulator registers sit
 * behind the internal analog I2C bus (block 0x6D, host 1); the ROM's
 * rom_i2c_readReg_Mask/rom_i2c_writeReg_Mask drive it, called through
 * psram_romcall because the ROM uses the windowed ABI.
 *
 * The arithmetic below is rtc_init.c's, unchanged (same names, same
 * rounding), so the voltage is the one IDF would pick for this chip.
 */
enum {
	EFUSEBASE	= 0x60007000,
	EF_SYS3		= 0x50,		/* blk_version_minor [26:24] */
	EF_SYS4		= 0x54,		/* k_rtc_ldo [19:13], k_dig_ldo [26:20], v_rtc_dbias20 lo5 [31:27] */
	EF_SYS5		= 0x58,		/* v_rtc_dbias20 hi3 [2:0], v_dig_dbias20 [10:3], dig_dbias_hvt [15:11] */
	EF_PART1D4	= 0x6C,		/* blk_version_major [1:0] */

	I2C_DIG_REG	= 0x6D,
	I2C_DIG_HOST	= 1,
	I2C_EXT_RTC_DREG = 4,		/* bits [4:0] */
	I2C_EXT_DIG_DREG = 6,		/* bits [4:0] */

	ROM_I2C_READ_MASK  = 0x40005d54,	/* rom_i2c_readReg_Mask */
	ROM_I2C_WRITE_MASK = 0x40005d6c,	/* rom_i2c_writeReg_Mask */

	K_RTC_MID	= 198,		/* K_RTC_MID_MUL10000 */
	K_DIG_MID	= 211,
	V_RTC_MID	= 10181,	/* V_RTC_MID_MUL10000 */
	V_DIG_MID	= 10841,

	PLL_FREQ_SEL	= 1<<2,		/* SYSTEM_PLL_FREQ_SEL: 1 = 480 MHz */
};

extern ulong psram_romcall(void *fn, ulong *args, ulong *save);
static ulong	dbargs[13];
static ulong	dbsave[4];

int	dbias240dig = 28, dbias240rtc = 28;	/* IDF defaults */
int	dbiassrc;			/* 1 = from eFuse, 0 = defaults */
int	dbiassavedig = -1, dbiassavertc = -1;	/* before dbiasup() */
static int	dbiasready;
static Lock	cpulock;
#ifdef CPU240FORCE
int	cpu240force = 1;	/* QEMU does not model PLL_FREQ_SEL */
#else
int	cpu240force;
#endif

static ulong
efuse(int off)
{
	return *(volatile ulong*)(EFUSEBASE+off);
}

static int
regi2cget(int reg)
{
	dbargs[0] = I2C_DIG_REG;
	dbargs[1] = I2C_DIG_HOST;
	dbargs[2] = reg;
	dbargs[3] = 4;		/* msb */
	dbargs[4] = 0;		/* lsb */
	return psram_romcall((void*)ROM_I2C_READ_MASK, dbargs, dbsave) & 0x1F;
}

static void
regi2cput(int reg, int v)
{
	dbargs[0] = I2C_DIG_REG;
	dbargs[1] = I2C_DIG_HOST;
	dbargs[2] = reg;
	dbargs[3] = 4;
	dbargs[4] = 0;
	dbargs[5] = v & 0x1F;
	psram_romcall((void*)ROM_I2C_WRITE_MASK, dbargs, dbsave);
}

/* sign-magnitude fields of BLOCK1 (bit 6 or 7 is the sign) */
static int
sm(ulong v, int signbit)
{
	if(v & (1UL<<signbit))
		return -(int)(v & ((1UL<<signbit)-1));
	return (int)v;
}

/* rtc_init.c, get_rtc_dbias_by_efuse */
static int
rtcdbias(int digdbias, int krtc, int kdig, int vrtc20, int vdig20)
{
	long vrtc, vdig, kr, kd, target, v;
	int d;

	vrtc = V_RTC_MID + vrtc20*10000/500;
	vdig = V_DIG_MID + vdig20*10000/500;
	kr = K_RTC_MID + krtc;
	kd = K_DIG_MID + kdig;
	target = vdig + kd*(digdbias - 20);
	for(d = 15; d < 31; d++){
		v = vrtc + kr*(d - 20);
		if(v >= target - 250)
			break;
	}
	return d;
}

/* rtc_init.c, rtc_set_stored_dbias: only the 240 MHz pair is needed */
static void
dbiascalc(void)
{
	ulong s3, s4, s5;
	int minor, major, hvt, krtc, kdig, vrtc20, vdig20, dig1v3, d;
	long vdig, kd;

	if(dbiasready)
		return;
	dbiasready = 1;
	s3 = efuse(EF_SYS3);
	s4 = efuse(EF_SYS4);
	s5 = efuse(EF_SYS5);
	minor = (s3 >> 24) & 7;
	major = efuse(EF_PART1D4) & 3;
	if(!((major <= 1 && minor == 1) || major > 1 || (major == 1 && minor >= 2)))
		return;		/* no PVT data: IDF defaults */
	hvt = (s5 >> 11) & 0x1F;
	if(hvt == 0)
		return;
	krtc = sm((s4 >> 13) & 0x7F, 6);
	kdig = sm((s4 >> 20) & 0x7F, 6);
	vrtc20 = sm(((s5 & 7) << 5) | ((s4 >> 27) & 0x1F), 7);
	vdig20 = sm((s5 >> 3) & 0xFF, 7);
	/* get_dig1v3_dbias_by_efuse: the ceiling (1.3 V) */
	vdig = V_DIG_MID + vdig20*10000/500;
	kd = K_DIG_MID + kdig;
	for(dig1v3 = 15; dig1v3 < 31; dig1v3++)
		if(vdig + kd*(dig1v3 - 20) >= 13000)
			break;
	d = hvt + 3;
	if(d > dig1v3)
		d = dig1v3;
	dbias240dig = d;
	dbias240rtc = rtcdbias(d, krtc, kdig, vrtc20, vdig20);
	dbiassrc = 1;
}

static void
dbiasup(void)
{
	dbiascalc();
	dbiassavedig = regi2cget(I2C_EXT_DIG_DREG);
	dbiassavertc = regi2cget(I2C_EXT_RTC_DREG);
	/* raise only: never lower a rail the ROM left higher */
	if(dbias240rtc > dbiassavertc)
		regi2cput(I2C_EXT_RTC_DREG, dbias240rtc);
	if(dbias240dig > dbiassavedig)
		regi2cput(I2C_EXT_DIG_DREG, dbias240dig);
	microdelay(40);
}

/*
 * Put back what dbiasup() found.  A readback below 15 (the bottom of
 * IDF's own search range) cannot be a working core voltage: it means the
 * read did not happen (QEMU does not model the analog bus), so the rails
 * stay at the 240 MHz values, which are higher and therefore safe.
 */
static void
dbiasdown(void)
{
	if(dbiassavedig < 15 || dbiassavertc < 15)
		return;
	regi2cput(I2C_EXT_RTC_DREG, dbiassavertc);
	regi2cput(I2C_EXT_DIG_DREG, dbiassavedig);
	microdelay(40);
}

/* the fastest frequency cpuset() accepts: 240 with the PLL at 480 MHz */
int
cpumaxmhz(void)
{
	if((*(volatile ulong*)(SYSTEMBASE+CPU_PER_CONF) & PLL_FREQ_SEL) || cpu240force)
		return 240;
	return 160;
}

/*
 * Change the CPU frequency: 80, 160 or 240 MHz.  Returns 0, or -1 for a
 * frequency this port does not run.
 *
 * The MSPI (SPI0/1, where flash and PSRAM live) has its own clock,
 * selected by SPI_MEM_CORE_CLK_SEL from the PLL -- it does NOT follow the
 * CPU (see spimem_flash_ll_get_source_freq_mhz in IDF).  So it is not
 * touched: flash stays at 80 MHz and PSRAM at 40, and the switch can be
 * made with code running from IROM.  APB stays at 80 MHz at every CPU
 * frequency, so the UART, the SPI of the panel, the LEDC of the buzzer
 * and the SYSTIMER (the kernel clock) keep their pace.
 *
 * What depends on the CPU clock is delay()/microdelay(), and through
 * them the bit-banged I2C of the touch and of the sensors: both
 * implementations multiply by clockmhz (CCOUNTDELAY counts CPU cycles,
 * the old loops scale their iteration count), and clockmhz changes in
 * the same critical section as the divider, so the next wait is already
 * right.  A wait that is in flight on the other side of the switch is
 * off for that one call (longer when going down, shorter when going up);
 * the I2C retries cover a single short edge.
 *
 * The period selector is CPU_PERIOD_SEL with the PLL at 480 MHz:
 * 0 = PLL/6 = 80, 1 = PLL/3 = 160, 2 = PLL/2 = 240.  The order follows
 * IDF: going up, raise the voltage (240 only) and open the LDO slaves
 * first (CPU MHz / 80 slaves: SLAVE_PD = 7 >> n), then switch; going
 * down, switch first, then lower.  SLAVE_PD is never closed below what
 * the boot left (1, as round 63 validated at 160) -- 80 MHz keeps it.
 *
 * Round 83 made it bidirectional (80 <-> 160); 240 MHz is new here.
 */
int
cpuset(int mhz)
{
	volatile ulong *per, *sys, *rtc;
	ulong v, sel;
	int old, pd;

	if(mhz != 80 && mhz != 160 && mhz != 240)
		return -1;
	per = (volatile ulong*)(SYSTEMBASE+CPU_PER_CONF);
	sys = (volatile ulong*)(SYSTEMBASE+SYSCLK_CONF);
	rtc = (volatile ulong*)(RTCBASE+RTC_DATE);	/* LDO slaves [18:13] */
	if(mhz == 240 && (*per & PLL_FREQ_SEL) == 0 && !cpu240force){
		print("cpu: PLL at 320 MHz, 240 MHz not available\n");
		return -1;
	}
	ilock(&cpulock);
	old = clockmhz;
	if(old == mhz){
		iunlock(&cpulock);
		return 0;
	}
	sel = (mhz == 240) ? 2 : (mhz == 160) ? 1 : 0;
	pd = 7 >> (mhz/80);			/* 3, 1, 0 */
	if(mhz > old){
		if(mhz == 240)
			dbiasup();
		v = *rtc;
		if(((v >> 13) & 0x3F) > pd)
			*rtc = (v & ~(0x3FUL<<13)) | ((ulong)pd<<13);
	}
	*sys = (*sys & ~(3UL<<10)) | (1UL<<10);		/* SOC_CLK = PLL */
	*per = (*per & ~3UL) | sel;
	clockmhz = mhz;
	if(mhz < old){
		if(old == 240){
			dbiasdown();
			v = *rtc;
			*rtc = (v & ~(0x3FUL<<13)) | (1UL<<13);	/* back to the boot's 1 */
		}
	}
	iunlock(&cpulock);
	if(mhz == 240 || old == 240)
		print("cpu: %d -> %d MHz (period=%lud, LDO=%lud, dbias dig=%d rtc=%d %s, saved %d/%d)\n",
			old, mhz, sel, (*rtc >> 13) & 0x3F, dbias240dig, dbias240rtc,
			dbiassrc ? "efuse" : "default", dbiassavedig, dbiassavertc);
	else
		print("cpu: %d -> %d MHz (period=%lud, LDO=%lud)\n",
			old, mhz, sel, (*rtc >> 13) & 0x3F);
	return 0;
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
/*
 * CPU accounting (/dev/kprocs, the `cpu=' of the beat, the cpu stream).
 * Two SYSTIMER reads around each waiti give the time the core really
 * stood still; the Dis VM idle (disidleus, dis.c) misses the kprocs (the
 * epd sending a frame, touch, uart, Wi-Fi), which run while the VM
 * sleeps.  The interrupt that ends a waiti is counted as idle.  The time
 * in light sleep (sleep.c) is kept apart in cpusleepus.
 */
uvlong	cpuidleus;
uvlong	cpusleepus;

void
idlehands(void)
{
#ifdef IDLEWAIT
	uvlong t0, t1;

	if(clockok){
		t0 = perfnowus();
		__asm__ __volatile__("waiti 0" ::: "memory");
		t1 = perfnowus();
		if(t0 != 0 && t1 > t0)
			cpuidleus += t1 - t0;
	}
#endif
}

/* sched() around every process switch: the slice a process ran */
void
cpuin(Proc *p)
{
	p->cpuin = perfnowus();
}

void
cpuout(Proc *p)
{
	uvlong t;

	t = perfnowus();
	if(p->cpuin != 0 && t > p->cpuin)
		p->cpuus += t - p->cpuin;
	p->cpuin = 0;
}

/*
 * CPU busy % over the window since the last call with the same state,
 * from the real idle; -1 on the first call or without the SYSTIMER.
 */
int
cpubusy(uvlong *lastus, uvlong *lastidle)
{
	uvlong now, dt, di;
	int busy;

	now = perfnowus();
	busy = -1;
	if(*lastus != 0 && now > *lastus){
		dt = now - *lastus;
		di = cpuidleus - *lastidle;
		if(di > dt)
			di = dt;
		busy = 100 - (int)(di*100/dt);
	}
	*lastus = now;
	*lastidle = cpuidleus;
	return busy;
}

/*
 * Kernel uptime in ms: this is what /dev/power (energy profile) and card
 * 09 show as "on for".  It comes from the clock ticks (HZ), not from the
 * RTC: the RTC is wall time (it can be set) and uptime is not.  It goes
 * round in 49.7 days: compare differences only.
 */
ulong
clockuptimems(void)
{
	return (ulong)m->ticks * (ulong)MS2HZ;
}
