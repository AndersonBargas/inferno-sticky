/*
 * Energy profiles of the Sticky.
 *
 * A profile is a set of knobs that really change how much the device
 * works while it is awake (the idle loop stops the core with `waiti'
 * between interrupts, see clock.c idlehands; the light sleep, which stops
 * the whole chip, is sleep.c), so what a profile changes is:
 *
 *   cpu     CPU frequency: 80, 160 or 240 MHz (clock.c, cpuset).  It is
 *           the coarsest knob: the Limbo interpreter, the epd wait loops
 *           and the whole drawing path scale with it.  Measured on
 *           silicon (round 63): in the epd, sending the planes drops from
 *           221 ms to 69 ms per plane going from 80 to 160 MHz.  delay()
 *           and microdelay() follow the clock, so the I2C buses and the
 *           panel timings keep their real pace at every frequency.
 *   beat    period of the `beat: ...' line on the console (beat.c,
 *           beatset).  Shorter = more log (and more UART).
 *   wake    idle wake interval of the GT911 (touch.c, touchwakeset): how
 *           often the touch kproc pulses INT to find out whether the chip
 *           is alive.  Short = the first touch after a pause shows up
 *           sooner; long = less current in the touch.
 *   quiet   silence window of the epd (epd.c, epdsetquiet): how long the
 *           panel waits for drawing to stop before sending the image.
 *           Long = fewer refreshes (less energy, more delay); short =
 *           more refreshes (a more "alive" interface, more energy).
 *
 * The three profiles:
 *
 *   saver        80 MHz, beat 10 s, touch wake 10 s, quiet 250 ms
 *   balanced    160 MHz, beat  5 s, touch wake  5 s, quiet 150 ms (boot)
 *   performance 240 MHz, beat  2 s, touch wake  1 s, quiet 100 ms
 *
 * The old Portuguese names (eco, econômico, equilibrado, desempenho) and
 * the short ones (bal, perf) are still accepted.
 *
 * Everything is a file: /dev/power (devsensors.c) reads profstr() and
 * passes writes to profctl():
 *
 *   saver | balanced | performance      switch profile
 *   profile <name>                      the same
 *   cpu 80|160|240                      only the CPU (the rest stays)
 *   sleep [s], autosleep <s>|off,       light sleep (sleep.c)
 *   sleepmode pll|full
 *
 * The kernel keeps no state across a reboot.  Persistence lives in a
 * file, /data/power, that whoever wants it writes (the settings program
 * does): one or more of the lines above.  profload() runs it once at
 * boot, after /data is mounted -- unless the last reset was a watchdog,
 * a brownout or a clock/power glitch, in which case the boot stays on
 * balanced so a profile that does not hold on this unit cannot put it in
 * a reset loop.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "kernel.h"

int	powprofile = ProfBal;

static char *profnames[Nprof] = {
	"saver",
	"balanced",
	"performance",
};

/* (cpu MHz, beat ms, wake ms, quiet ms) */
static struct {
	int	mhz;
	int	beatms;
	int	wakems;
	int	quietms;
} proftab[Nprof] = {
	[ProfEco]	= {  80, 10000, 10000, 250 },
	[ProfBal]	= { 160,  5000,  5000, 150 },
	[ProfPerf]	= { 240,  2000,  5000, 100 },
};
/*
 * Touch wake: 5 s in "performance" too (it was 1 s).  In the field test
 * (2026-12-18) a pulse on the GT911's INT every second left the touch
 * deaf for tens of seconds at a time, until the automatic rearm, and
 * the wake's report replayed the previous tap.  5 s is the interval
 * validated on the glass.
 */

static struct {
	char	*name;
	int	n;
} profalias[] = {
	"eco",		ProfEco,
	"economico",	ProfEco,
	"econômico",	ProfEco,
	"powersave",	ProfEco,
	"bal",		ProfBal,
	"equilibrado",	ProfBal,
	"perf",		ProfPerf,
	"desempenho",	ProfPerf,
};

static char	*loadmsg = "none";	/* what profload() did (shown in /dev/power) */

char*
profnth(int n)
{
	if(n < 0 || n >= Nprof)
		return "?";
	return profnames[n];
}

int
profidx(char *s)
{
	int i;

	for(i = 0; i < Nprof; i++)
		if(strcmp(s, profnames[i]) == 0)
			return i;
	for(i = 0; i < nelem(profalias); i++)
		if(strcmp(s, profalias[i].name) == 0)
			return profalias[i].n;
	return -1;
}

/*
 * Apply profile n.  Idempotent: calling again with the same n reapplies
 * the four knobs (cheap: cpuset returns at once if the frequency is
 * already the requested one).  If the CPU refuses the profile's
 * frequency (240 MHz on a chip whose PLL is at 320) the profile still
 * applies, at 160 MHz.
 */
static int
profapply(int n)
{
	if(n < 0 || n >= Nprof)
		return -1;
	powprofile = n;
	/* CPU first: it is what changes the cost of everything else */
	if(cpuset(proftab[n].mhz) < 0)
		cpuset(160);
	beatset(proftab[n].beatms);
	touchwakeset(proftab[n].wakems);
	epdsetquiet(proftab[n].quietms);
	if(wifipshook != nil)
		wifipshook(profwifips());
	return 0;
}

/*
 * WiFi power save follows the profile: off in performance (the radio
 * stays awake, ping ~12 ms), modem sleep in balanced and saver (the
 * radio sleeps between DTIM beacons; ping 100-200 ms, but the radio is
 * the largest drain on the battery).  The wifi driver, when there is
 * one, sets wifipshook and also reads profwifips() after each join.
 */
void	(*wifipshook)(int);
static int	wifipsforce = -1;	/* `wifips on|off' (tests); -1 = follow the profile */

int
profwifips(void)
{
	if(wifipsforce >= 0)
		return wifipsforce;
	return powprofile != ProfPerf;
}

int
profset(char *name)
{
	return profapply(profidx(name));
}

/*
 * One control line (see the header).  Returns nil, or the error text.
 */
char*
profctl(char *line)
{
	char *f[4];
	int nf, mhz;

	nf = tokenize(line, f, nelem(f));
	if(nf == 0)
		return "power: use saver|balanced|performance, profile <name> or cpu 80|160|240";
	/* sleep [s], autosleep <s>|off, sleepmode pll|full (sleep.c) */
	if(issleepcmd(f[0]))
		return sleepctl(nf, f);
	if(nf == 2 && strcmp(f[0], "profile") == 0){
		if(profset(f[1]) < 0)
			return "power: unknown profile (saver|balanced|performance)";
		return nil;
	}
	if(nf == 2 && strcmp(f[0], "wifips") == 0){
		/* override for tests: on, off, or auto (follow the profile) */
		if(strcmp(f[1], "on") == 0)
			wifipsforce = 1;
		else if(strcmp(f[1], "off") == 0)
			wifipsforce = 0;
		else if(strcmp(f[1], "auto") == 0)
			wifipsforce = -1;
		else
			return "power: wifips on|off|auto";
		if(wifipshook != nil)
			wifipshook(profwifips());
		return nil;
	}
	if(nf == 2 && strcmp(f[0], "cpu") == 0){
		mhz = strtol(f[1], nil, 0);
		if(cpuset(mhz) < 0)
			return "power: cpu must be 80, 160 or 240";
		return nil;
	}
	if(nf == 1 && profset(f[0]) == 0)
		return nil;
	return "power: use saver|balanced|performance, profile <name> or cpu 80|160|240";
}

/*
 * Boot default: balanced (160 MHz).  The `PROFILE=eco' Makefile knob
 * builds an image that boots in another profile without touching the
 * code.  Runs from main(), before Dis.
 */
int
profinit(void)
{
#ifndef PROFILE
#define	PROFILE	"balanced"
#endif
	int n;

	n = profidx(PROFILE);
	if(n < 0)
		n = ProfBal;
	profapply(n);
	return 0;
}

/*
 * Reset cause of the PRO CPU (RTC_CNTL_RESET_STATE_REG [5:0]); see
 * soc/reset_reasons.h in IDF.  The saved profile is only trusted after a
 * normal start: power on, software reset (reboot), USB reset (esptool).
 */
enum {
	RTC_RESET_STATE	= 0x60008038,
};

static int
resetcause(void)
{
	return *(volatile ulong*)RTC_RESET_STATE & 0x3F;
}

static int
resetnormal(int c)
{
	switch(c){
	case 0x01:	/* power on */
	case 0x03:	/* RTC_CNTL_SW_SYS_RST */
	case 0x0C:	/* RTC_CNTL_SW_PROCPU_RST */
	case 0x15:	/* USB UART */
	case 0x16:	/* USB JTAG */
		return 1;
	}
	return 0;
}

/*
 * Apply /data/power, once, from the init kproc after /data is bound.
 * Each line is a profctl() command; # starts a comment.
 */
void
profload(void)
{
	static char buf[128];
	static char msg[64];
	char *p, *e, *err;
	int fd, n, c;

	if(waserror()){
		loadmsg = "none";
		return;
	}
	fd = kopen("/data/power", OREAD);
	if(fd < 0){
		poperror();
		return;
	}
	n = kread(fd, buf, sizeof buf - 1);
	kclose(fd);
	poperror();
	if(n <= 0)
		return;
	buf[n] = 0;
	c = resetcause();
	if(!resetnormal(c)){
		snprint(msg, sizeof msg, "skipped(reset=0x%x)", c);
		loadmsg = msg;
		print("power: last reset was 0x%x (watchdog/brownout?); /data/power ignored, staying on %s\n",
			c, profnames[powprofile]);
		return;
	}
	err = nil;
	for(p = buf; *p; p = e){
		e = strchr(p, '\n');
		if(e == nil)
			e = p + strlen(p);
		else
			*e++ = 0;
		if(strchr(p, '#') != nil)
			*strchr(p, '#') = 0;
		while(*p == ' ' || *p == '\t')
			p++;
		if(*p == 0)
			continue;
		/* never sleep at boot: `sleep' belongs to /dev/power only */
		if(strncmp(p, "sleep", 5) == 0 && (p[5] == 0 || p[5] == ' ' || p[5] == '\t'))
			continue;
		if((err = profctl(p)) != nil)
			print("power: /data/power: %s\n", err);
	}
	loadmsg = err == nil ? "ok" : "error";
	print("power: /data/power applied: profile=%s cpu=%d\n", profnames[powprofile], clockmhz);
}

/*
 * Text of /dev/power.  One key=value line, no commas, so the shell and
 * any program can read it with the same simple parser as /dev/battery:
 *
 *   profile=balanced cpu=160 beat=5000 wake=5000 quiet=150 maxcpu=240 saved=ok uptime=123456ms
 *     autosleep=0 sleepmode=pll sleepio=gpio sleeps=0 rejects=0 slept=0s lastwake=none
 *
 * (one line; the second half comes from sleep.c, sleepstr).
 * `cpu' is the real frequency (it differs from the profile's after a
 * `cpu N' command).  `saved' says what happened to /data/power at boot:
 * none (no file), ok, error, or skipped(reset=0xNN).  `uptime' comes
 * from the kernel clock (clockuptimems), not from the RTC.
 */
char*
profstr(char *buf, int n)
{
	char sb[192];

	snprint(buf, n, "profile=%s cpu=%d beat=%d wake=%d quiet=%d wifips=%s maxcpu=%d saved=%s uptime=%ludms %s\n",
		profnames[powprofile], clockmhz, proftab[powprofile].beatms,
		proftab[powprofile].wakems, proftab[powprofile].quietms,
		profwifips() ? "on" : "off",
		cpumaxmhz(), loadmsg, clockuptimems(), sleepstr(sb, sizeof sb));
	return buf;
}
