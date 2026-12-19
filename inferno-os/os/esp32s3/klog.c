/*
 * Kernel console ring -- the source of /dev/log (see devsensors.c).
 *
 * The kernel's `print' ends in putstrn0() -> screenputs() -> uartputs()
 * (os/esp32s3/uart.c).  uartputs delivers each message here, so what the
 * UART shows is what the ring stores -- with ONE exception, the filter:
 *
 *   - "epd: r#..." (3 lines per refresh, epd.c) and "flush#..." (screen.c)
 *     leave the ring.  It is not cosmetic: the Log window is a Tk client,
 *     every new line becomes a drawing, every drawing becomes a panel
 *     refresh, and every refresh prints the 3 epd lines -- infinite
 *     feedback, one 1.42 s refresh after another.  The UART still sees
 *     those lines (the filter only applies to the ring).
 *
 * Everything else goes in whole, line by line: the ring has 16 KB and
 * keeps the last ~16 KB of the console (the boot fits).  Writes never
 * block (if nobody reads, the oldest is overwritten); reads block when
 * there is nothing new, which removes the need for poll/sleep -- this
 * port has no timer interrupt, so Sys->sleep does not return (port-plan
 * §62.7).  With blocking reads, the reader sleeps in the kernel and wakes
 * on the print's wakeup: zero busy waiting.
 *
 * Consumers:
 *   /dev/log      read = "tail -f" of the console (the toolbar's Log
 *                 window); write = inject a line (testing/echo from
 *                 programs: echo oi > /dev/log).
 *   /dev/logctl   write "clear" zeroes the ring; read returns the state
 *                 ("total=... oldest=... bytes=...").
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	Logsize	= 16*1024,	/* power of 2: the index becomes a mask */
	Logmax	= 256,		/* maximum piece of a stored line */
};

static char	klogring[Logsize];
static Lock	kloglock;
static Rendez	klogrend;
static ulong	klogtotal;	/* bytes ja' produzidos (offset absoluto) */
static int	kloghead;	/* next write index */
static int	klogvalid;	/* useful bytes in the ring (<= Logsize) */

/*
 * Line under construction: the filter only decides when the '\n' arrives.
 * A line larger than Logmax is flushed in pieces (the first piece carries
 * the filter; the following ones are always kept).
 */
static char	klogline[Logmax];
static int	kloglen;
static int	klogbol = 1;	/* 1 = start of line */

static char *klogdrop[] = {
	"epd: r#",		/* 3 lines per refresh: would feed the window back */
	"epd: framebuffer identico",	/* same (every action that changes nothing) */
	"flush#",		/* screen.c prints the first flushes */
	"beat: ",		/* periodic (5 s): would keep the window refreshing */
	"vmachine: startup",	/* noise from the Dis scheduler (1 per resumption) */
};

static void
klogappend(char *s, int n)
{
	int i;

	for(i = 0; i < n; i++){
		klogring[kloghead] = s[i];
		kloghead = (kloghead + 1) & (Logsize-1);
	}
	klogtotal += n;
	klogvalid += n;
	if(klogvalid > Logsize)
		klogvalid = Logsize;
}

/*
 * Each line goes in with the time it ended, "[   12.34] ", so the Log
 * window can tell when things happened (the UART has its own, finer
 * stamps; see uart.c).  Added after the filter, which matches the line's
 * own start.  Nothing if the SYSTIMER does not count (QEMU without it).
 */
static void
klogstamp(void)
{
	char b[24], *p;
	uvlong us;
	ulong sec, cs;
	int i;

	us = perfnowus();
	if(us == 0)
		return;
	sec = us / 1000000;
	cs = (us % 1000000) / 10000;
	p = b + sizeof b;
	*--p = ' ';
	*--p = ']';
	*--p = '0' + cs % 10;
	*--p = '0' + cs / 10;
	*--p = '.';
	i = 0;
	do{
		*--p = '0' + sec % 10;
		sec /= 10;
		i++;
	}while(sec != 0);
	while(i++ < 5)
		*--p = ' ';
	*--p = '[';
	klogappend(p, b + sizeof b - p);
}

static int
klogfiltered(char *line, int n)
{
	int i, m;

	for(i = 0; i < nelem(klogdrop); i++){
		m = strlen(klogdrop[i]);
		if(n >= m && memcmp(line, klogdrop[i], m) == 0)
			return 1;
	}
	return 0;
}

/*
 * Kernel console entry point (uart.c).  Called with any string, including
 * one without a trailing '\n'; builds the lines and applies the filter.
 */
void
klogputs(char *s, int n)
{
	char c;
	int i, drop;

	if(n <= 0)
		return;
	lock(&kloglock);
	for(i = 0; i < n; i++){
		c = s[i];
		if(c == '\n'){
			drop = klogbol && klogfiltered(klogline, kloglen);
			if(!drop){
				if(klogbol)
					klogstamp();
				klogappend(klogline, kloglen);
				klogappend("\n", 1);
			}
			kloglen = 0;
			klogbol = 1;
			continue;
		}
		if(kloglen >= Logmax-1){
			drop = klogbol && klogfiltered(klogline, kloglen);
			if(!drop){
				if(klogbol)
					klogstamp();
				klogappend(klogline, kloglen);
			}
			kloglen = 0;
			klogbol = 0;	/* the rest of the line has no filter */
		}
		klogline[kloglen++] = c;
	}
	unlock(&kloglock);
	wakeup(&klogrend);
}

/*
 * Deferred console (performance session): the UART at 115200 costs ~87 us
 * per byte, and the boot prints ~7 KB of diagnostics (=~0.6 s) BEFORE the
 * first pixel.  `klogconsole(0)' silences the UART and leaves the text
 * only in the ring (16 KB, the whole boot fits); `klogconsole(1)' flushes
 * the ring to the UART (in order, once) and reconnects the live output.
 * No diagnostic is lost: it arrives after the first refresh instead of
 * delaying the drawing.
 *
 * Callers: main.c (silences), epd.c (flushes at the end of the 1st
 * refresh), beat.c (safety net), trap.c (before printing a failure).
 */
void
klogconsole(int on)
{
	ulong start, i;
	static char buf[2048];
	int n;

	static int busy;

	if(busy)				/* does not re-enter (trap in the middle of the flush) */
		return;
	if(on){
		if(!kprintmute)			/* ja' despejado */
			return;
		busy = 1;
		kprintmute = 0;
		start = klogstart();
		n = 0;
		for(i = 0; i < klogvalid && n < sizeof buf - 1; i++){
			buf[n++] = klogring[(start + i) & (Logsize-1)];
			if(n == sizeof buf - 1 || i == klogvalid-1){
				buf[n] = 0;
				uartputs(buf, n);
				n = 0;
			}
		}
		busy = 0;
	}else
		kprintmute = 1;
}

/* absolute offset of the oldest byte still in the ring */
ulong
klogstart(void)
{
	ulong v;

	lock(&kloglock);
	v = klogtotal - klogvalid;
	unlock(&kloglock);
	return v;
}

static int
klogwait(void *arg)
{
	return *(ulong*)arg < klogtotal;
}

/*
 * Read: return what exists starting at `off' and block if `off' has
 * already reached the end (the "follow" of /dev/log).
 *
 * The kernel's rread() adds the returned value to c->offset after the
 * call; when the reader fell behind (the ring wrapped), the read starts
 * at klogstart() and c->offset is corrected HERE to the same point --
 * otherwise the caller would add n to an old offset and the next read
 * would repeat the same stretch.
 */
long
klogread(Chan *c, void *a, long n, vlong off)
{
	ulong start, avail, want, i;
	char *p;

	if(n <= 0)
		return n;
	if(up == nil)
		return 0;
	for(;;){
		lock(&kloglock);
		start = klogtotal - klogvalid;
		if((ulong)off < start){
			lock(c);
			if((ulong)c->offset < start)
				c->offset = start;
			unlock(c);
			off = start;
		}
		avail = klogtotal - (ulong)off;
		unlock(&kloglock);
		if(avail != 0)
			break;
		/* sleep until a print wakes it (the sleep already raises Eintr if
		 * the process is killed) */
		sleep(&klogrend, klogwait, &off);
	}
	want = n < avail ? (ulong)n : avail;
	p = a;
	for(i = 0; i < want; i++)
		p[i] = klogring[((ulong)off + i) & (Logsize-1)];
	return want;
}

/* write: inject bytes into the ring without the filter (used by echo > /dev/log) */
long
klogwrite(void *a, long n)
{
	if(n <= 0)
		return n;
	lock(&kloglock);
	klogappend(a, n);
	unlock(&kloglock);
	wakeup(&klogrend);
	return n;
}

void
klogclear(void)
{
	lock(&kloglock);
	kloghead = 0;
	klogvalid = 0;
	unlock(&kloglock);
}

/* state for /dev/logctl (one line of text) */
int
klogstat(char *buf, int n)
{
	ulong total, valid;

	lock(&kloglock);
	total = klogtotal;
	valid = klogvalid;
	unlock(&kloglock);
	return snprint(buf, n, "total=%lud oldest=%lud bytes=%lud ring=%d\n%s",
		total, total-valid, valid, Logsize, uartstatstr());
}

/*
 * One line for a wait that actually hit its cap, with the name of the wait
 * and how long it ran before giving up.  A cap that expires silently is
 * the one thing the field logs cannot show, so every capped loop calls
 * this: the next "4 minutes" report names the culprit and how many times
 * it fired.  `n' is the caller's counter; after the first hit, only every
 * 100th prints -- a stuck poll must not flood the UART.
 *
 * Unit: ms when the wait lasted at least 1 s (boot/lateinit/cfgproc/
 * touchwake), us below that (the flash WIP poll, ~0.5 s).
 */
void
timeoutlog(char *name, ulong us, int n)
{
	if(n > 1 && (n % 100) != 0)
		return;
	if(us >= 1000000)
		print("timeout: %s apos %lud ms (esperas=%d)\n", name, us/1000, n);
	else
		print("timeout: %s apos %lud us (esperas=%d)\n", name, us, n);
}
