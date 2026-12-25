/*
 * Light sleep of the ESP32-S3.
 *
 * In light sleep the chip stops the CPU and gates the digital clocks, but
 * keeps the internal SRAM, the PSRAM and every register: when a wake
 * source fires, the CPU goes on from the instruction after the sleep, with
 * the processes, the namespace and the screen exactly as they were.  It
 * is the middle ground between the idle `waiti' (clock.c idlehands, the
 * core stops but the 100 Hz tick, the PLL and every peripheral keep
 * running) and `poweroff' (power.c, the rail goes away).
 *
 * Wake sources, and only these:
 *
 *   - the GPIOs the board names (boardsleepprep: the Sticky's three
 *     buttons), low level;
 *   - the RTC timer, when a duration is given (`sleep 30').
 *
 * The touch screen is NOT a wake source on purpose: in a pocket the
 * glass is touched all the time.  The board puts the GT911 to sleep
 * before and throws away whatever it saw (touch.c, touchsuspend).
 *
 * The sequence follows ESP-IDF v5.5 (esp_hw_support/sleep_modes.c,
 * port/esp32s3/rtc_sleep.c and rtc_clk.c); the register values and the
 * names in the comments are IDF's, so the two can be read side by side:
 *
 *   C, caches on:   wait for the buttons to be released, the board quiets
 *                   its devices, calibrate the RTC slow clock against the
 *                   SYSTIMER, go down to 80 MHz, splhi, arm the GPIO and
 *                   timer wakes, program the RTC power state machine
 *                   (rtc_sleep_init + rtc_sleep_low_init);
 *   IRAM, caches    sleepcore(), on a DRAM stack: suspend the I/D caches
 *   suspended:      (nothing may touch flash or PSRAM from here), in
 *                   `full' mode switch the CPU to XTAL and power the BBPLL
 *                   down, set SLEEP_EN and wait for the wake/reject
 *                   interrupt (the CPU stalls inside that loop), in `full'
 *                   mode power the BBPLL up, calibrate it and go back to
 *                   PLL, resume the caches;
 *   C again:        restore the GPIOs, advance the kernel clock by the
 *                   time slept (measured on the RTC timer), splx, restore
 *                   the CPU frequency, the board wakes its devices.
 *
 * Three modes (`sleepmode' in /dev/power):
 *
 *   xtal  the default: the CPU goes to the 40 MHz XTAL for the sleep
 *         (as IDF always does), the BBPLL and XTAL stay forced on, and
 *         at wake the CPU goes straight back to the PLL (no
 *         recalibration).  On silicon `pll' slept and never came back:
 *         the CPU waking on the PLL source is the suspect.
 *
 *   pll   the CPU stays on the PLL at 80 MHz and the BBPLL and XTAL are
 *         forced on during the sleep.  The CPU core and the digital
 *         clocks stop; every clock the kernel runs on stays as it was, so
 *         nothing has to be brought back.  The first default; on silicon
 *         it slept and did not wake (sleep-r2).
 *   full  what IDF does: CPU on XTAL, BBPLL and XTAL off during the sleep
 *         (digital LDO at its sleep level), BBPLL reconfigured on the
 *         analog I2C bus at wake (rtc_clk_bbpll_configure).  The lowest
 *         current.
 *
 * Time: in `full' the SYSTIMER stops with the XTAL, so the kernel tick
 * (m->ticks, the base of Sys->millisec, alarms and /dev/time) would lose
 * the time slept.  The RTC timer keeps counting on the slow clock; its
 * rate is calibrated against the SYSTIMER right before each sleep (20 ms,
 * ~0.04%) and clockadvance() adds the difference to m->ticks.  Every
 * tsleep that expired during the sleep fires at the next tick.
 *
 * Everything is a file: /dev/power takes `sleep [seconds]',
 * `autosleep <seconds>|off' and `sleepmode xtal|pll|full', and shows the
 * state in its line (profile.c, profstr).  sysinit writes the saved
 * values (/data/config) at boot.  See docs/light-sleep.md.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "kernel.h"
#include "../port/error.h"

#define	R(a)	(*(volatile ulong*)(a))

enum {
	/* RTC_CNTL (soc/esp32s3/register/soc/rtc_cntl_reg.h) */
	RTCCNTL		= 0x60008000,
	OPTIONS0	= RTCCNTL+0x00,
	SLPTIMER0	= RTCCNTL+0x04,
	SLPTIMER1	= RTCCNTL+0x08,
	TIMEUPDATE	= RTCCNTL+0x0C,
	TIMELOW0	= RTCCNTL+0x10,
	TIMEHIGH0	= RTCCNTL+0x14,
	STATE0		= RTCCNTL+0x18,
	TIMER1		= RTCCNTL+0x1C,
	TIMER2		= RTCCNTL+0x20,
	WAKEUPSTATE	= RTCCNTL+0x3C,
	INTRAW		= RTCCNTL+0x44,
	INTCLR		= RTCCNTL+0x4C,
	REJECTCONF	= RTCCNTL+0x68,
	CLKCONF		= RTCCNTL+0x74,
	SDIOCONF	= RTCCNTL+0x7C,
	BIASCONF	= RTCCNTL+0x80,
	RTCREG		= RTCCNTL+0x84,
	PWC		= RTCCNTL+0x88,
	REGDRVCTRL	= RTCCNTL+0x8C,
	DIGPWC		= RTCCNTL+0x90,
	REJECTCAUSE	= RTCCNTL+0x128,
	WAKEUPCAUSE	= RTCCNTL+0x130,
	RTCDATE		= RTCCNTL+0x1FC,

	/* OPTIONS0 */
	BB_I2C_FORCE_PD		= 1<<6,
	BB_I2C_FORCE_PU		= 1<<7,
	BBPLL_I2C_FORCE_PD	= 1<<8,
	BBPLL_I2C_FORCE_PU	= 1<<9,
	BBPLL_FORCE_PD		= 1<<10,
	BBPLL_FORCE_PU		= 1<<11,
	XTL_FORCE_PU		= 1<<13,
	PLLPD		= BB_I2C_FORCE_PD|BBPLL_FORCE_PD|BBPLL_I2C_FORCE_PD,
	PLLPU		= BB_I2C_FORCE_PU|BBPLL_FORCE_PU|BBPLL_I2C_FORCE_PU,

	MAIN_TIMER_ALARM_EN	= 1<<16,	/* SLP_TIMER1 */
	TIME_UPDATE		= 1UL<<31,
	SLEEP_EN		= 1UL<<31,	/* STATE0 */
	SLP_REJECT_CAUSE_CLR	= 1<<1,

	/* TIMER1 / TIMER2 fields */
	PLL_BUF_WAIT_S	= 24,	PLL_BUF_WAIT_M	= 0xFF,
	XTL_BUF_WAIT_S	= 14,	XTL_BUF_WAIT_M	= 0x3FF,
	CK8M_WAIT_S	= 6,	CK8M_WAIT_M	= 0xFF,
	TOUCH_WAIT_S	= 15,	TOUCH_WAIT_M	= 0x1FF,
	PLL_BUF_WAIT_SLP	= 1,	/* RTC_CNTL_PLL_BUF_WAIT_SLP_CYCLES */
	XTL_BUF_WAIT_SLP_US	= 250,
	CK8M_WAIT_SLP		= 4,
	TOUCH_WAIT_SLP		= 0xFF,	/* ULPCP_TOUCH_START_WAIT_IN_SLEEP */
	TOUCH_WAIT_DEF		= 0x10,

	WAKEUP_ENA_S	= 15,	WAKEUP_ENA_M	= 0x1FFFF,
	REJECT_ENA_S	= 12,	REJECT_ENA_M	= 0x3FFFF,
	LIGHT_SLP_REJECT_EN	= 1<<30,
	DEEP_SLP_REJECT_EN	= 1UL<<31,

	SLP_WAKEUP_INT	= 1<<0,
	SLP_REJECT_INT	= 1<<1,
	MAIN_TIMER_INT	= 1<<10,

	/* wake sources (soc/rtc.h) */
	GPIO_TRIG_EN	= 1<<2,
	TIMER_TRIG_EN	= 1<<3,

	CK8M_FORCE_PU	= 1<<26,	/* CLK_CONF */
	XTAL_NOGATING	= 1<<28,
	SDIO_FORCE	= 1<<22,	/* SDIO_CONF */
	SDIO_PD_EN	= 1<<21,

	/* BIAS_CONF */
	DBG_ATTEN_DEEP_S	= 18,
	DBG_ATTEN_MON_S		= 22,
	BIAS_SLEEP_DEEP		= 1<<16,
	BIAS_SLEEP_MON		= 1<<17,
	PD_CUR_DEEP		= 1<<14,
	PD_CUR_MON		= 1<<15,
	DBG_ATTEN_LSLP_DEFAULT	= 5,
	DBG_ATTEN_LSLP_NODROP	= 0,

	REGULATOR_FORCE_PU	= 1UL<<31,	/* RTC_CNTL_REG */
	FASTMEM_FORCE_LPU	= 1<<8,		/* PWC */
	SLOWMEM_FORCE_LPU	= 1<<11,
	RTC_PD_EN		= 1<<20,
	DG_VDD_DRV_B_SLP_S	= 12,		/* REGULATOR_DRV_CTRL */
	DG_VDD_DRV_B_SLP	= 0xF,
	DG_WRAP_PD_EN		= 1UL<<31,	/* DIG_PWC */
	WIFI_PD_EN		= 1<<30,
	CPU_TOP_PD_EN		= 1<<29,
	DG_PERI_PD_EN		= 1<<28,
	LSLP_MEM_FORCE_PU	= 1<<4,
	SLAVE_PD_S		= 13,		/* RTC_CNTL_DATE */
	DEFAULT_LDO_SLAVE	= 7,

	/* analog I2C: digital regulator (regi2c_dig_reg.h), BBPLL (regi2c_bbpll.h) */
	I2C_DIG_REG		= 0x6D,
	I2C_DIG_HOST		= 1,
	EXT_RTC_DREG_SLEEP	= 5,
	EXT_DIG_DREG_SLEEP	= 7,
	DBIAS_SLP		= 5,	/* RTC_CNTL_DBIAS_SLP */
	DBIAS_1V10		= 23,	/* RTC_CNTL_DBIAS_1V10 */
	I2C_BBPLL		= 0x66,
	I2C_BBPLL_HOST		= 1,
	ROM_I2C_WRITE		= 0x40005d60,	/* rom_i2c_writeReg */
	ROM_I2C_WRITE_MASK	= 0x40005d6c,	/* rom_i2c_writeReg_Mask */
	I2C_MST_ANA_CONF0	= 0x6000E040,
	BBPLL_STOP_FORCE_HIGH	= 1<<2,
	BBPLL_STOP_FORCE_LOW	= 1<<3,
	BBPLL_CAL_DONE		= 1<<24,

	/* cache (the same ROM entry points flashwr_safe uses, l.s) */
	ROM_SUSPEND_ICACHE	= 0x4004f3a0,
	ROM_SUSPEND_DCACHE	= 0x4004f42c,
	ROM_RESUME_ICACHE	= 0x4004f3f4,
	ROM_RESUME_DCACHE	= 0x4004f480,

	/* SYSTEM: CPU clock (clock.c) */
	CPU_PER_CONF	= 0x600C0010,	/* CPUPERIOD_SEL [1:0], PLL_FREQ_SEL [2] */
	SYSCLK_CONF	= 0x600C0060,	/* PRE_DIV_CNT [9:0], SOC_CLK_SEL [11:10] */

	/* GPIO and RTC IO, for the wake pins */
	GPIOBASE	= 0x60004000,
	GPIO_STATUS	= GPIOBASE+0x44,
	GPIO_STATUS_W1TC= GPIOBASE+0x4C,
	GPIO_PIN0	= GPIOBASE+0x74,
	PIN_INT_TYPE_S	= 7,
	PIN_INT_TYPE_M	= 7,
	PIN_WAKEUP	= 1<<10,
	LOW_LEVEL	= 4,		/* GPIO_INTR_LOW_LEVEL */
	GPIO_IN		= GPIOBASE+0x3C,
	NGPIO		= 49,
	RTCGPIO_PIN0	= 0x60008400+0x28,
	RTCGPIO_STATUS	= 0x60008400+0x18,	/* [31:10]: RTC GPIO n at bit n+10 */
	RTCGPIO_STATUS_W1TC= 0x60008400+0x20,
	RTCGPIO_IN	= 0x60008400+0x24,	/* [31:10] */
	RTCGPIO_S	= 10,
	NRTCGPIO	= 22,

	UART0_STATUS	= 0x6000001C,	/* TXFIFO_CNT [25:16] */

	Nwakepin	= 8,
	CALMS		= 20,		/* slow clock calibration window */
	CALDEFHZ	= 136000,	/* RC_SLOW nominal, if calibration fails */
#ifdef FAULTTEST
	SPINMAX		= 400000,	/* QEMU takes 10 s for the ones below */
#else
	SPINMAX		= 20000000,	/* the wait for wake/reject, see sleepcore */
#endif
	PLLSPINMAX	= 400000,	/* the wait for the BBPLL calibration */
	MINSECS		= 1,
	REWAKEGRACEMS	= 3000,		/* autosleep: awake this long after a timer wake */
	BOOTGRACEMS	= 60000,	/* autosleep: never in the first minute */
};

enum {
	SlpPll,
	SlpXtal,
	SlpFull,
};
static char *modenames[] = { "pll", "xtal", "full" };

/* which side of the pads arms the wake (`sleepio' in /dev/power) */
enum {
	IoGpio,		/* GPIO_PINn only: the light-sleep path of the TRM */
	IoRtc,		/* RTC_GPIO_PINn only */
	IoBoth,		/* both, as IDF's gpio_wakeup_enable does */
	IoNone,		/* buttons not armed: timer only (a test) */
};
static char *ionames[] = { "gpio", "rtc", "both", "none" };

/*
 * Everything sleepcore() touches: in DRAM (.bss), never on the caller's
 * stack, which may be in PSRAM.
 */
typedef struct Slp Slp;
struct Slp {
	int	mode;
	ulong	wakeena;
	ulong	rejectena;
	/* out */
	ulong	raw;
	ulong	cause;
	ulong	rcause;
	ulong	spins;
	ulong	pllspins;
	/* saved by the core */
	ulong	iauto, dauto;
	ulong	sysclk, date;
	ulong	args[13];
};

static Slp	slp;
static ulong	slpstack[256] __attribute__((aligned(16)));	/* 1 KB of DRAM */

extern ulong	sleep_romcall(void *fn, ulong *args);
extern void	sleep_onstack(void (*fn)(void*), void *arg, void *top);
extern ulong	psram_romcall(void *fn, ulong *args, ulong *save);
extern uvlong	clockst(void);
extern void	clockadvance(uvlong us);
extern int	wdtpause(void);
extern void	wdtresume(int);
extern ulong	uartrxbytes;
extern ulong	consrxchars;

/* configuration (sleepctl) */
static int	sleepmode = SlpXtal;
static int	sleepio = IoGpio;
static ulong	autosleepms;		/* 0 = off */
static ulong	sleepatms;		/* uptime to go to sleep at (sleepin), 0 = none */
static ulong	wakeatms;		/* uptime to wake at (wakein), 0 = none */

/* state and statistics (sleepstr) */
static QLock	sleeplk;
static int	sleeping;
static ulong	nsleeps, nrejects, nnosleep;
static uvlong	sleptus;		/* total */
static ulong	lastsleptms;
static char	*lastwhy = "none";
static char	lastwhybuf[24];
static ulong	slowhz = CALDEFHZ;
static ulong	lastinputs;		/* input counter at the last check */
static ulong	lastinputms;		/* uptime of the last input */
static ulong	lastwakems;		/* uptime of the last wake */

/* ------------------------------------------------------------------ */
/* the part that runs with the caches suspended */

#define	IRAM	__attribute__((section(".iram.flash"), noinline))

/*
 * Write analog I2C register `reg' of block `blk' (rom_i2c_writeReg),
 * from IRAM, through the IRAM ROM call.
 */
static void IRAM
coreregi2c(int blk, int reg, int v)
{
	slp.args[0] = blk;
	slp.args[1] = 1;	/* host id: 1 for both blocks */
	slp.args[2] = reg;
	slp.args[3] = v & 0xFF;
	sleep_romcall((void*)ROM_I2C_WRITE, slp.args);
}

static void IRAM
coreregi2cmask(int blk, int reg, int msb, int lsb, int v)
{
	slp.args[0] = blk;
	slp.args[1] = 1;
	slp.args[2] = reg;
	slp.args[3] = msb;
	slp.args[4] = lsb;
	slp.args[5] = v;
	sleep_romcall((void*)ROM_I2C_WRITE_MASK, slp.args);
}

static void IRAM
corespin(ulong cycles)
{
	ulong t0, t;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(t0));
	do
		__asm__ __volatile__("rsr.ccount %0" : "=a"(t));
	while(t - t0 < cycles);
}

/*
 * BBPLL at 480 MHz from the 40 MHz XTAL: rtc_clk_bbpll_configure() and
 * clk_ll_bbpll_set_config() of IDF, with the values of the 40 MHz case.
 * PLL_FREQ_SEL (the digital half) is left as the boot set it.
 */
static void IRAM
corepllconfig(void)
{
	ulong n;

	/* regi2c_ctrl_ll_bbpll_calibration_start */
	R(I2C_MST_ANA_CONF0) &= ~BBPLL_STOP_FORCE_HIGH;
	R(I2C_MST_ANA_CONF0) |= BBPLL_STOP_FORCE_LOW;

	coreregi2c(I2C_BBPLL, 4, 0x6B);			/* MODE_HF, 480 MHz */
	coreregi2c(I2C_BBPLL, 2, (5<<4) | 0);		/* OC_REF_DIV: dchgp 5, div_ref 0 */
	coreregi2c(I2C_BBPLL, 3, 8);			/* OC_DIV_7_0 */
	coreregi2cmask(I2C_BBPLL, 5, 2, 0, 0);		/* OC_DR1 */
	coreregi2cmask(I2C_BBPLL, 5, 6, 4, 0);		/* OC_DR3 */
	coreregi2c(I2C_BBPLL, 6, (1<<6) | (3<<4) | 3);	/* OC_DCUR: dlref 1, dhref 3, dcur 3 */
	coreregi2cmask(I2C_BBPLL, 9, 1, 0, 3);		/* OC_VCO_DBIAS */

	for(n = 0; n < PLLSPINMAX; n++)
		if(R(I2C_MST_ANA_CONF0) & BBPLL_CAL_DONE)
			break;
	slp.pllspins = n;
	corespin(10*40);				/* 10 us at 40 MHz */

	/* regi2c_ctrl_ll_bbpll_calibration_stop */
	R(I2C_MST_ANA_CONF0) &= ~BBPLL_STOP_FORCE_LOW;
	R(I2C_MST_ANA_CONF0) |= BBPLL_STOP_FORCE_HIGH;
}

/*
 * The sleep itself.  Runs on slpstack (DRAM), with interrupts masked and
 * the CPU at 80 MHz.  No calls out of IRAM, no PSRAM, no 64-bit
 * arithmetic (libgcc is in flash): only registers, slp and the ROM.
 */
static void IRAM
sleepcore(void *a)
{
	ulong v, n;

	USED(a);
	slp.args[0] = 0;
	slp.iauto = sleep_romcall((void*)ROM_SUSPEND_ICACHE, slp.args);
	slp.dauto = sleep_romcall((void*)ROM_SUSPEND_DCACHE, slp.args);

	if(slp.mode != SlpPll){
		/* rtc_clk_cpu_freq_to_xtal(40, 1): divider first, then source */
		slp.sysclk = R(SYSCLK_CONF);
		R(SYSCLK_CONF) = slp.sysclk & ~0x3FFUL;
		R(SYSCLK_CONF) = slp.sysclk & ~(0x3FFUL | (3UL<<10));
		slp.date = R(RTCDATE);
		R(RTCDATE) = (slp.date & ~(0x3FUL<<SLAVE_PD_S)) | ((ulong)DEFAULT_LDO_SLAVE<<SLAVE_PD_S);
	}
	if(slp.mode == SlpFull)
		R(OPTIONS0) |= PLLPD;	/* rtc_clk_bbpll_disable */

	/* rtc_sleep_start */
	v = R(WAKEUPSTATE) & ~((ulong)WAKEUP_ENA_M<<WAKEUP_ENA_S);
	R(WAKEUPSTATE) = v | (slp.wakeena<<WAKEUP_ENA_S);
	v = R(REJECTCONF) & ~((ulong)REJECT_ENA_M<<REJECT_ENA_S);
	R(REJECTCONF) = v | (slp.rejectena<<REJECT_ENA_S);
	R(INTCLR) = SLP_WAKEUP_INT|SLP_REJECT_INT;
	R(STATE0) |= SLP_REJECT_CAUSE_CLR;
	R(STATE0) |= SLEEP_EN;
	/*
	 * The CPU stalls inside this loop until a wake source fires.  The
	 * bound is for a chip (or an emulator) that never takes the
	 * request: ~0.5 s of spinning at 80 MHz, then go on as if it had
	 * been rejected.
	 */
	for(n = 0; n < SPINMAX; n++)
		if(R(INTRAW) & (SLP_WAKEUP_INT|SLP_REJECT_INT))
			break;
	slp.spins = n;
	slp.raw = R(INTRAW) & (SLP_WAKEUP_INT|SLP_REJECT_INT);
	slp.cause = R(WAKEUPCAUSE) & 0x1FFFF;
	slp.rcause = R(REJECTCAUSE) & 0x3FFFF;
	R(INTCLR) = SLP_WAKEUP_INT|SLP_REJECT_INT;
	if(n == SPINMAX)
		R(STATE0) &= ~SLEEP_EN;	/* never started: take the request back */
	/* rtc_sleep_finish: default touch/COCPU wait after the wake */
	v = R(TIMER2) & ~((ulong)TOUCH_WAIT_M<<TOUCH_WAIT_S);
	R(TIMER2) = v | ((ulong)TOUCH_WAIT_DEF<<TOUCH_WAIT_S);

	if(slp.mode == SlpFull){
		/* rtc_clk_bbpll_enable + rtc_clk_bbpll_configure */
		R(OPTIONS0) &= ~PLLPD;
		corepllconfig();
	}
	if(slp.mode != SlpPll){
		/* rtc_clk_cpu_freq_to_pll_mhz(80): LDO slaves first, then the source */
		R(RTCDATE) = slp.date;
		R(SYSCLK_CONF) = slp.sysclk;
	}

	slp.args[0] = slp.iauto;
	sleep_romcall((void*)ROM_RESUME_ICACHE, slp.args);
	slp.args[0] = slp.dauto;
	sleep_romcall((void*)ROM_RESUME_DCACHE, slp.args);
}

/* ------------------------------------------------------------------ */
/* the rest runs normally */

static ulong	romargs[13];
static ulong	romsave[4];

static void
regi2cmask(int blk, int reg, int msb, int lsb, int v)
{
	romargs[0] = blk;
	romargs[1] = 1;
	romargs[2] = reg;
	romargs[3] = msb;
	romargs[4] = lsb;
	romargs[5] = v;
	psram_romcall((void*)ROM_I2C_WRITE_MASK, romargs, romsave);
}

/* RTC timer: 48 bits on the slow clock (rtc_cntl_ll_get_rtc_time) */
static uvlong
rtcnow(void)
{
	ulong lo, hi;

	R(TIMEUPDATE) = TIME_UPDATE;
	lo = R(TIMELOW0);
	hi = R(TIMEHIGH0) & 0xFFFF;
	return ((uvlong)hi<<32) | lo;
}

/*
 * Rate of the RTC slow clock (RC_SLOW, nominally 136 kHz, +-5% from chip
 * to chip and with temperature), against the SYSTIMER's 16 MHz.  A
 * counter that does not move (QEMU) keeps the nominal value.
 */
static ulong
slowcal(void)
{
	uvlong s0, s1, r0, r1, hz;

	int i;

	s0 = clockst();
	r0 = rtcnow();
	for(i = 0; i < 10000000; i++){
		s1 = clockst();
		if(s1 < s0 || s1 - s0 >= (uvlong)CALMS*16000)
			break;
	}
	r1 = rtcnow();
	if(s1 <= s0 || r1 <= r0)
		return 0;
	hz = (r1 - r0) * 16000000ULL / (s1 - s0);
	if(hz < 50000 || hz > 200000)
		return 0;
	return (ulong)hz;
}

static void
field(ulong reg, int shift, ulong mask, ulong v)
{
	R(reg) = (R(reg) & ~(mask<<shift)) | ((v & mask)<<shift);
}

/*
 * rtc_sleep_get_default_config + rtc_sleep_init + rtc_sleep_low_init for
 * a light sleep that keeps the digital domain, the RTC peripherals (the
 * GPIO wake needs them) and VDD_SDIO (flash and PSRAM keep their power:
 * the PSRAM holds the heap).  The RC 8 MHz is not used by anything and
 * goes down.  `full' also lets the XTAL go and drops the digital LDO.
 */
static void
sleepinit(int mode)
{
	int xtal;
	ulong v;

	xtal = mode != SlpFull;		/* xtal_fpu */

	R(DIGPWC) &= ~(WIFI_PD_EN|CPU_TOP_PD_EN|DG_PERI_PD_EN);
	R(PWC) &= ~RTC_PD_EN;

	/* sleep voltages (I2C_DIG_REG_EXT_*_DREG_SLEEP) */
	regi2cmask(I2C_DIG_REG, EXT_RTC_DREG_SLEEP, 4, 0, DBIAS_1V10);
	regi2cmask(I2C_DIG_REG, EXT_DIG_DREG_SLEEP, 4, 0, xtal ? DBIAS_1V10 : DBIAS_SLP);

	v = R(BIASCONF);
	v &= ~((0xFUL<<DBG_ATTEN_DEEP_S) | (0xFUL<<DBG_ATTEN_MON_S) |
		BIAS_SLEEP_DEEP | BIAS_SLEEP_MON | PD_CUR_DEEP | PD_CUR_MON);
	if(xtal){
		/* digital >= 1.1 V; bias and current monitor on (the _ON values are 0) */
		v |= (ulong)DBG_ATTEN_LSLP_NODROP<<DBG_ATTEN_DEEP_S;
	}else{
		v |= (ulong)DBG_ATTEN_LSLP_DEFAULT<<DBG_ATTEN_DEEP_S;
		v |= BIAS_SLEEP_DEEP | PD_CUR_DEEP | BIAS_SLEEP_MON | PD_CUR_MON;
	}
	/* DBG_ATTEN_MONITOR stays 0 (RTC_CNTL_DBG_ATTEN_MONITOR_DEFAULT) */
	R(BIASCONF) = v;

	/* light sleep: the digital wrapper keeps its power */
	field(REGDRVCTRL, DG_VDD_DRV_B_SLP_S, 0xFF, DG_VDD_DRV_B_SLP);
	R(DIGPWC) &= ~DG_WRAP_PD_EN;
	/* memories forced on */
	R(DIGPWC) |= LSLP_MEM_FORCE_PU;
	R(PWC) |= FASTMEM_FORCE_LPU|SLOWMEM_FORCE_LPU;

	R(RTCREG) |= REGULATOR_FORCE_PU;
	R(CLKCONF) &= ~CK8M_FORCE_PU;			/* int_8m_pd_en */

	/* VDD_SDIO by the state machine, and never powered down */
	R(SDIOCONF) &= ~(SDIO_FORCE|SDIO_PD_EN);

	R(REJECTCONF) |= DEEP_SLP_REJECT_EN|LIGHT_SLP_REJECT_EN;
	field(TIMER2, TOUCH_WAIT_S, TOUCH_WAIT_M, TOUCH_WAIT_SLP);

	if(xtal){
		R(OPTIONS0) |= XTL_FORCE_PU;
		R(CLKCONF) |= XTAL_NOGATING;
		R(OPTIONS0) = (R(OPTIONS0) & ~PLLPD) | PLLPU;	/* the CPU runs on it */
	}else{
		R(OPTIONS0) &= ~(XTL_FORCE_PU|PLLPU);
		R(CLKCONF) &= ~XTAL_NOGATING;
	}

	/* rtc_sleep_low_init(slowclk, light) */
	field(TIMER1, PLL_BUF_WAIT_S, PLL_BUF_WAIT_M, PLL_BUF_WAIT_SLP);
	v = (ulong)((uvlong)XTL_BUF_WAIT_SLP_US * slowhz / 1000000) + 1;
	field(TIMER1, XTL_BUF_WAIT_S, XTL_BUF_WAIT_M, v);
	field(TIMER1, CK8M_WAIT_S, CK8M_WAIT_M, CK8M_WAIT_SLP);
}

static volatile ulong*
gpiopin(int p)
{
	return (volatile ulong*)(GPIO_PIN0 + 4*p);
}

static volatile ulong*
rtcgpiopin(int p)
{
	return (volatile ulong*)(RTCGPIO_PIN0 + 4*p);
}

static ulong	savepin[Nwakepin], savertc[Nwakepin];
static uvlong	straygpio;	/* pins outside the mask that had the wake bit */
static ulong	strayrtc;

/*
 * Arm `low level' wake on the pins of mask: the digital GPIO_PINn
 * and/or the RTC IO pin, as sleepio says (IDF's gpio_wakeup_enable sets
 * both).  The pads keep their function; no interrupt is enabled.  Any
 * other pin with a wake bit left over would turn the GPIO source on by
 * itself: those are cleared for the sleep and put back afterwards.
 * The pending status of both sides is cleared before arming.
 */
static void
wakepins(ulong mask, int on)
{
	int p, i, dig, rtc;
	ulong v;

	dig = sleepio == IoGpio || sleepio == IoBoth;
	rtc = sleepio == IoRtc || sleepio == IoBoth;
	if(on){
		straygpio = 0;
		strayrtc = 0;
		for(p = 0; p < NGPIO; p++)
			if((p >= 32 || (mask & (1UL<<p)) == 0) && (*gpiopin(p) & PIN_WAKEUP)){
				straygpio |= 1ULL<<p;
				*gpiopin(p) &= ~PIN_WAKEUP;
			}
		for(p = 0; p < NRTCGPIO; p++)
			if((mask & (1UL<<p)) == 0 && (*rtcgpiopin(p) & PIN_WAKEUP)){
				strayrtc |= 1UL<<p;
				*rtcgpiopin(p) &= ~PIN_WAKEUP;
			}
		R(GPIO_STATUS_W1TC) = mask;
		R(RTCGPIO_STATUS_W1TC) = (mask & ((1UL<<NRTCGPIO)-1)) << RTCGPIO_S;
	}
	i = 0;
	for(p = 0; p < 32 && i < Nwakepin; p++){
		if((mask & (1UL<<p)) == 0)
			continue;
		if(on){
			savepin[i] = *gpiopin(p);
			if(dig){
				v = savepin[i] & ~((ulong)PIN_INT_TYPE_M<<PIN_INT_TYPE_S);
				*gpiopin(p) = v | ((ulong)LOW_LEVEL<<PIN_INT_TYPE_S) | PIN_WAKEUP;
			}
			if(p < NRTCGPIO){
				savertc[i] = *rtcgpiopin(p);
				if(rtc){
					v = savertc[i] & ~((ulong)PIN_INT_TYPE_M<<PIN_INT_TYPE_S);
					*rtcgpiopin(p) = v | ((ulong)LOW_LEVEL<<PIN_INT_TYPE_S) | PIN_WAKEUP;
				}
			}
		}else{
			*gpiopin(p) = savepin[i];
			if(p < NRTCGPIO)
				*rtcgpiopin(p) = savertc[i];
		}
		i++;
	}
	if(!on){
		for(p = 0; p < NGPIO; p++)
			if(straygpio & (1ULL<<p))
				*gpiopin(p) |= PIN_WAKEUP;
		for(p = 0; p < NRTCGPIO; p++)
			if(strayrtc & (1UL<<p))
				*rtcgpiopin(p) |= PIN_WAKEUP;
		R(GPIO_STATUS_W1TC) = mask;
		R(RTCGPIO_STATUS_W1TC) = (mask & ((1UL<<NRTCGPIO)-1)) << RTCGPIO_S;
	}
}

/*
 * What the pads looked like just before the sleep request, printed when
 * the chip rejects it: the levels on both sides, the pending status and
 * the stray wake bits say which source was already active.
 */
typedef struct Iodiag Iodiag;
struct Iodiag {
	ulong	in, rtcin, st, rtcst;
};
static Iodiag	iobefore;

static void
iosnap(Iodiag *d)
{
	d->in = R(GPIO_IN);
	d->rtcin = R(RTCGPIO_IN) >> RTCGPIO_S;
	d->st = R(GPIO_STATUS);
	d->rtcst = R(RTCGPIO_STATUS) >> RTCGPIO_S;
}

static void
iodiag(ulong mask)
{
	Iodiag a;

	iosnap(&a);
	print("sleep: diag io=%s mask=%#lux in=%#lux/%#lux rtcin=%#lux/%#lux "
		"st=%#lux/%#lux rtcst=%#lux/%#lux stray=%#llux/%#lux raw=%#lux cause=%#lux rcause=%#lux wake=%#lux\n",
		ionames[sleepio], mask,
		iobefore.in & mask, a.in & mask,
		iobefore.rtcin & mask, a.rtcin & mask,
		iobefore.st, a.st, iobefore.rtcst, a.rtcst,
		straygpio, strayrtc, slp.raw, slp.cause, slp.rcause, slp.wakeena);
}

/* is any wake pin low (a button still held)? */
static int
pinsheld(ulong mask)
{
	int p;

	for(p = 0; p < 32; p++)
		if((mask & (1UL<<p)) && i2cpinread(p) == 0)
			return 1;
	return 0;
}

static void
uartdrain(void)
{
	int i;

	for(i = 0; i < 200000; i++)
		if(((R(UART0_STATUS) >> 16) & 0x3FF) == 0)
			break;
}

static ulong
inputs(void)
{
	return uartrxbytes + consrxchars + boardinputs();
}

static ulong
nowms(void)
{
	return clockuptimems();
}

static void
setwhy(char *s)
{
	strecpy(lastwhybuf, lastwhybuf+sizeof lastwhybuf, s);
	lastwhy = lastwhybuf;
}

/*
 * Devices that work by themselves, with DMA or a radio: they must stop
 * before the clocks do, and before the power goes (reterminal-sticky,
 * batoff).  A driver registers a pair once, at its start.  off() may sleep
 * and may raise; on() puts back what off() stopped, also when off() did
 * not finish or did not run.
 */
enum {
	Nsleephook	= 6,
};
static struct {
	char	*name;
	void	(*off)(void);
	void	(*on)(void);
} hooks[Nsleephook];
static int	nhook;
static int	hookoff;		/* how many are stopped */

/*
 * One pair more, for what the others share: its off() runs after every
 * hook's and its on() before theirs.  The radio's PHY is the case: the
 * Bluetooth controller still needs it for its reset, after the Wi-Fi
 * left the network.
 */
static void	(*lastoff)(void);
static void	(*laston)(void);
static int	lastdone;

void
sleephooklast(void (*off)(void), void (*on)(void))
{
	lastoff = off;
	laston = on;
}

void
sleephook(char *name, void (*off)(void), void (*on)(void))
{
	int i;

	for(i = 0; i < nhook; i++)
		if(hooks[i].off == off)
			return;
	if(nhook >= nelem(hooks)){
		print("sleep: no room for the device %s\n", name);
		return;
	}
	hooks[nhook].name = name;
	hooks[nhook].off = off;
	hooks[nhook].on = on;
	nhook++;
}

/*
 * The process a device needs to work again.  kproc waits for a slot or for
 * memory, and whoever asked for the sleep can be killed there: the
 * microphone was left with no process, and neither its close nor the next
 * sleep ended.
 */
void
kprocsure(char *name, void (*f)(void*))
{
	while(waserror())
		;
	faultstep(StepProc);
	kproc(name, f, nil, 0);
	poperror();
}

static void
devson(ulong pins)
{
	int i;

	boardsleepdone(pins);
	if(lastdone){
		lastdone = 0;
		if(!waserror()){
			laston();
			poperror();
		}else
			print("sleep: the shared device did not come back: %s\n", up->env->errstr);
	}
	while(hookoff > 0){
		i = --hookoff;
		if(waserror()){
			print("sleep: %s did not come back: %s\n", hooks[i].name, up->env->errstr);
			continue;
		}
		hooks[i].on();
		poperror();
	}
	sleeping = 0;
}

/*
 * Whoever wrote `sleep' can be killed while a device stops: give them all
 * back, or the screen and the touch stay off for good.
 */
static void
devsoff(void)
{
	sleeping = 1;
	if(waserror()){
		devson(0);
		nexterror();
	}
	while(hookoff < nhook){
		faultstep(StepDevoff);
		hooks[hookoff++].off();
	}
	if(lastoff != nil){
		lastdone = 1;
		lastoff();
	}
	faultstep(StepBoard);
	boardsleepprep();
	faultstep(StepQuiet);
	poperror();
}

/* everything quiet, for a power off; devsresume if the power stays on */
void
devsquiet(void)
{
	qlock(&sleeplk);
	if(waserror()){
		qunlock(&sleeplk);
		nexterror();
	}
	devsoff();
	poperror();
}

void
devsresume(void)
{
	devson(0);
	lastinputms = nowms();
	qunlock(&sleeplk);
}

/*
 * Light sleep until a wake pin goes low or, with secs > 0, for at most
 * secs seconds.  Returns nil, or why it did not sleep.  Blocks the
 * caller for the whole sleep.
 */
char*
lightsleep(int secs, char *who)
{
	ulong mask, pins, dms, saveopt, saveclk, savesdio;
	uvlong r0, r1, s0, s1, ticks, rus, sus, us;
	int s, old, i, wd;
	char *err;

	if(secs < 0)
		return "sleep: negative time";
	/* a wake scheduled with wakein bounds every sleep until it passes */
	if(wakeatms != 0){
		ulong now = nowms();
		if((long)(wakeatms - now) <= 1000)
			wakeatms = 0;
		else if(secs == 0 || (wakeatms - now)/1000 < (ulong)secs)
			secs = (wakeatms - now + 999)/1000;
	}
	qlock(&sleeplk);
	if(waserror()){
		qunlock(&sleeplk);
		nexterror();
	}
	err = nil;
	if((err = otabusy()) != nil)
		goto out;
	mask = boardsleepmask();
	if(sleepio == IoNone && secs == 0){
		err = "sleep: sleepio none wakes only by the timer; give a time";
		goto out;
	}
	if(mask == 0 && secs == 0){
		err = "sleep: this board has no wake button; give a time";
		goto out;
	}
	/* the press that asked for the sleep would wake it at once */
	for(i = 0; i < 300 && pinsheld(mask); i++)
		tsleep(&up->sleep, return0, nil, 10);
	if(pinsheld(mask)){
		err = "sleep: a button is held";
		goto out;
	}

	if(sleepio == IoNone)
		mask = 0;	/* secs > 0: checked above */
	print("sleep: %s, mode %s, wake on %s%s%s\n", who,
		modenames[sleepmode],
		mask ? "buttons" : "",
		mask && secs ? " or " : "",
		secs ? "timer" : "");
	/* let the console say it (klog prints from a kproc) */
	tsleep(&up->sleep, return0, nil, 50);
	faultstep(StepAsked);
	devsoff();	/* after this nothing may raise */

	i = slowcal();
	if(i > 0)
		slowhz = i;

	old = clockmhz;
	if(old != 80)
		cpuset(80);
	uartdrain();	/* after cpuset, which prints */

	s = splhi();
	wd = wdtpause();
	saveopt = R(OPTIONS0);
	saveclk = R(CLKCONF);
	savesdio = R(SDIOCONF);
	memset(&slp, 0, sizeof slp);
	slp.mode = sleepmode;
	slp.wakeena = 0;
	if(mask){
		wakepins(mask, 1);
		slp.wakeena |= GPIO_TRIG_EN;
	}
	sleepinit(sleepmode);
	r0 = rtcnow();
	s0 = clockst();
	if(secs > 0){
		ticks = r0 + (uvlong)secs * slowhz;
		R(SLPTIMER0) = (ulong)ticks;
		R(SLPTIMER1) = (ulong)(ticks>>32) & 0xFFFF;
		R(INTCLR) = MAIN_TIMER_INT;
		R(SLPTIMER1) |= MAIN_TIMER_ALARM_EN;
		slp.wakeena |= TIMER_TRIG_EN;
	}
	slp.rejectena = slp.wakeena;
	iosnap(&iobefore);

	sleep_onstack(sleepcore, nil, slpstack + nelem(slpstack));

	r1 = rtcnow();
	s1 = clockst();
#ifdef FAULTTEST
	switch(faultop(FaultChip, 0)){
	case FaultReject:
		slp.raw = SLP_REJECT_INT;
		slp.rcause = GPIO_TRIG_EN;
		break;
	case FaultWoke:
		/*
		 * As in `full': the RTC timer counted, the SYSTIMER stopped.
		 * On top of what the wait took here, which is time too.
		 */
		slp.raw = SLP_WAKEUP_INT;
		slp.cause = TIMER_TRIG_EN;
		r1 += (uvlong)secs*slowhz;
		s1 = s0;
		break;
	}
#endif
	if(slp.raw & SLP_REJECT_INT)
		iodiag(mask);	/* before wakepins() puts the pins back */
	pins = R(GPIO_STATUS) & mask;
	for(i = 0; pins == 0 && i < 32; i++)	/* the status may not latch: the level */
		if((mask & (1UL<<i)) && i2cpinread(i) == 0)
			pins |= 1UL<<i;
	if(mask)
		wakepins(mask, 0);
	boardsleepwoke(slp.raw & SLP_REJECT_INT ? 0 : pins);
	R(SLPTIMER1) &= ~MAIN_TIMER_ALARM_EN;
	R(INTCLR) = MAIN_TIMER_INT;
	/* the clocks as the kernel had them (the PLL and XTAL run again) */
	R(OPTIONS0) = saveopt;
	R(CLKCONF) = saveclk;
	R(SDIOCONF) = savesdio;

	/*
	 * Time slept: the SYSTIMER if it kept counting (`pll' may), else
	 * the RTC.  Either way the tick did not: interrupts were masked,
	 * so the clock interrupt ran at most once for the whole sleep.
	 */
	rus = r1 > r0 ? (r1 - r0) * 1000000ULL / slowhz : 0;
	sus = s1 > s0 ? (s1 - s0) / 16 : 0;
	us = sus*10 >= rus*9 ? sus : rus;
	clockadvance(us);
	wdtresume(wd);
	splx(s);

	if(old != 80)
		cpuset(old);
	devson(pins);
	dms = (ulong)(us / 1000);
	lastwakems = nowms();

	/*
	 * It did not sleep: autosleep waits its whole time again.  Without
	 * this it tried every second for as long as the cause lasted, each
	 * time taking the touch and the panel down.
	 */
	if((slp.raw & SLP_WAKEUP_INT) == 0 || (slp.raw & SLP_REJECT_INT))
		lastinputms = lastwakems;
	if(slp.raw & SLP_REJECT_INT){
		nrejects++;
		snprint(lastwhybuf, sizeof lastwhybuf, "rejected(0x%lux)", slp.rcause);
		lastwhy = lastwhybuf;
		print("sleep: rejected (cause 0x%lux): a wake source was already active\n", slp.rcause);
	}else if(slp.raw == 0){
		nnosleep++;
		setwhy("nosleep");
		print("sleep: the chip did not sleep (no wake/reject in %lud spins)\n", slp.spins);
	}else{
		nsleeps++;
		sleptus += us;
		lastsleptms = dms;
		if(slp.cause & GPIO_TRIG_EN){
			setwhy(boardpinname(pins));
			lastinputms = lastwakems;	/* a button is input */
		}else if(slp.cause & TIMER_TRIG_EN){
			setwhy("timer");
			if(wakeatms != 0 && (long)(wakeatms - nowms()) <= 1000)
				wakeatms = 0;	/* the scheduled wake: done */
		}
		else{
			snprint(lastwhybuf, sizeof lastwhybuf, "cause(0x%lux)", slp.cause);
			lastwhy = lastwhybuf;
		}
		print("sleep: woke by %s after %lud.%.3lud s (rtc %lud Hz%s)\n",
			lastwhy, dms/1000, dms%1000, slowhz,
			slp.mode == SlpFull ? (slp.pllspins < PLLSPINMAX ? ", pll ok" : ", PLL CAL TIMEOUT") : "");
	}
	lastinputs = inputs();
out:
	poperror();
	qunlock(&sleeplk);
	return err;
}

/* ------------------------------------------------------------------ */
/* autosleep */

/*
 * Every second: if nothing came in (touch, buttons, the console) for
 * autosleep seconds, sleep until a button.  Not on external power (the
 * battery is the reason to sleep, and the USB console would go quiet),
 * not in the first minute, and after a timer wake only a short grace.
 */
static Rendez	reqr;
static char	*reqwho;	/* a sleep asked for from interrupt-free code */
static int	powerkey = 1;	/* Power short press sleeps (buttons.c) */

static int
reqpending(void *a)
{
	USED(a);
	return reqwho != nil;
}

/*
 * Ask the sleep kproc to put the device to sleep now, until a button:
 * the Power key (buttons.c, short press with no reader of /dev/buttons).
 * Called from the buttons kproc, which must not sleep itself.
 */
void
sleeprequest(char *who)
{
	if(!powerkey || sleeping || (lastwakems && nowms() - lastwakems < 1000))
		return;
	if(boardsleepdelegate(who))
		return;		/* the window system draws its screen and asks */
	reqwho = who;
	wakeup(&reqr);
}

void
sleepkproc(void *arg)
{
	ulong n, now;
	char *who;

	USED(arg);
	lastinputms = nowms();
	for(;;){
		tsleep(&reqr, reqpending, nil, 1000);
		if((who = reqwho) != nil){
			reqwho = nil;
			if(!waserror()){
				lightsleep(0, who);
				poperror();
			}
			lastinputs = inputs();
			lastinputms = nowms();
			continue;
		}
		now = nowms();
		if(sleepatms != 0 && (long)(now - sleepatms) >= 0 && !sleeping){
			sleepatms = 0;
			if(boardsleepdelegate("scheduled"))
				continue;
			if(!waserror()){
				lightsleep(0, "scheduled");
				poperror();
			}
			continue;
		}
		n = inputs();
		if(n != lastinputs){
			lastinputs = n;
			lastinputms = now;
			continue;
		}
		if(autosleepms == 0 || sleeping)
			continue;
		if(now < BOOTGRACEMS || now - lastinputms < autosleepms)
			continue;
		if(now - lastwakems < REWAKEGRACEMS)
			continue;
		if(boardonbattery() == 0)
			continue;
		if(boardsleepdelegate("autosleep")){
			lastinputms = now;	/* asked once; again only after autosleep more */
			continue;
		}
		if(waserror()){
			lastinputms = nowms();
			continue;
		}
		if(lightsleep(0, "autosleep") != nil)	/* refused: not every second */
			lastinputms = nowms();
		poperror();
	}
}

/* ------------------------------------------------------------------ */
/* control: /dev/power and /data/sleep */

int
issleepcmd(char *s)
{
	return strcmp(s, "sleep") == 0 || strcmp(s, "autosleep") == 0 ||
		strcmp(s, "sleepmode") == 0 || strcmp(s, "sleepio") == 0 ||
		strcmp(s, "powerkey") == 0 || strcmp(s, "sleepin") == 0 ||
		strcmp(s, "wakein") == 0;
}

/*
 *   sleep [seconds]          sleep now, until a button (or the time)
 *   autosleep <seconds>|off  sleep after that long without input
 *   sleepmode xtal|pll|full       see the header
 *   sleepio gpio|rtc|both|none  which pad side arms the button wake
 *   powerkey sleep|off       a short Power press puts it to sleep
 *   sleepin <seconds>|off    go to sleep that long from now (once)
 *   wakein <seconds>|off     wake up that long from now, whatever the
 *                            sleeps in between (once)
 */
char*
sleepctl(int nf, char **f)
{
	int n;

	if(strcmp(f[0], "sleep") == 0){
		if(nf > 2)
			return "sleep: use sleep [seconds]";
		n = nf == 2 ? strtol(f[1], nil, 0) : 0;
		if(nf == 2 && n < MINSECS)
			return "sleep: seconds must be >= 1";
		return lightsleep(n, "requested");
	}
	if(strcmp(f[0], "autosleep") == 0){
		if(nf != 2)
			return "autosleep: use autosleep <seconds>|off";
		if(strcmp(f[1], "off") == 0 || strcmp(f[1], "0") == 0){
			autosleepms = 0;
			return nil;
		}
		n = strtol(f[1], nil, 0);
		if(n < 10)
			return "autosleep: at least 10 seconds (or off)";
		autosleepms = (ulong)n * 1000;
		return nil;
	}
	if(strcmp(f[0], "sleepmode") == 0){
		if(nf != 2)
			return "sleepmode: use sleepmode xtal|pll|full";
		for(n = 0; n < nelem(modenames); n++)
			if(strcmp(f[1], modenames[n]) == 0){
				sleepmode = n;
				return nil;
			}
		return "sleepmode: use sleepmode xtal|pll|full";
	}
	if(strcmp(f[0], "sleepin") == 0 || strcmp(f[0], "wakein") == 0){
		ulong *at;

		at = f[0][0] == 's' ? &sleepatms : &wakeatms;
		if(nf != 2)
			return f[0][0] == 's' ? "sleepin: use sleepin <seconds>|off" : "wakein: use wakein <seconds>|off";
		if(strcmp(f[1], "off") == 0 || strcmp(f[1], "0") == 0){
			*at = 0;
			return nil;
		}
		n = strtol(f[1], nil, 0);
		if(n < 10 || n > 7*24*3600)
			return "sleepin/wakein: 10 s to 7 days (or off)";
		*at = nowms() + (ulong)n*1000;
		if(*at == 0)
			*at = 1;
		return nil;
	}
	if(strcmp(f[0], "powerkey") == 0){
		if(nf == 2 && strcmp(f[1], "sleep") == 0)
			powerkey = 1;
		else if(nf == 2 && strcmp(f[1], "off") == 0)
			powerkey = 0;
		else
			return "powerkey: use powerkey sleep|off";
		return nil;
	}
	if(strcmp(f[0], "sleepio") == 0){
		for(n = 0; n < nelem(ionames); n++)
			if(nf == 2 && strcmp(f[1], ionames[n]) == 0){
				sleepio = n;
				return nil;
			}
		return "sleepio: use sleepio gpio|rtc|both|none";
	}
	return "sleep: unknown command";
}

/*
 * The sleep half of the /dev/power line (profstr appends it):
 *
 *   autosleep=300 sleepmode=xtal sleepio=gpio sleeps=4 rejects=0 slept=812s lastwake=power
 */
/* seconds until an uptime deadline, 0 if none or past */
static ulong
left(ulong at)
{
	ulong now;

	now = nowms();
	if(at == 0 || (long)(at - now) <= 0)
		return 0;
	return (at - now + 999)/1000;
}

char*
sleepstr(char *buf, int n)
{
	snprint(buf, n, "autosleep=%lud sleepin=%lud wakein=%lud powerkey=%s sleepmode=%s sleepio=%s sleeps=%lud rejects=%lud slept=%luds lastwake=%s",
		autosleepms/1000, left(sleepatms), left(wakeatms), powerkey ? "sleep" : "off", modenames[sleepmode], ionames[sleepio],
		nsleeps, nrejects, (ulong)(sleptus/1000000), lastwhy);
	return buf;
}

