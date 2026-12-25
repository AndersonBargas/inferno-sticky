/*
 * Console over UART0, polled.  No interrupts yet: enough to see the kernel
 * say hello, and later to host the 8250-like devuart/cons driver.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

extern void	fbdump(void);	/* screen.c: RLE dump of the framebuffer */

void	(*screenputs)(char*, int);

#define	STATUS	(*(volatile ulong*)UART_STATUS)
#define	FIFO	(*(volatile ulong*)UART_FIFO)

/*
 * USB-Serial/JTAG (0x60038000).  The IDF bootloader on this board was
 * configured with CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y, so the
 * ROM/bootloader appear on the native USB, but our kernel only wrote to
 * UART0 (GPIO43/44) -- invisible if the only connected port is USB.  We
 * mirror every byte here.  If the host is not reading, the 64-byte FIFO
 * fills; the wait is bounded and the byte is dropped (the console must
 * never stall the kernel because of USB).
 */
#define	USBJ_EP1	(*(volatile ulong*)0x60038000)
#define	USBJ_CONF	(*(volatile ulong*)0x60038004)
#define	USBJ_FREE	(1<<1)		/* SERIAL_IN_EP_DATA_FREE */
#define	USBJ_WRDONE	(1<<0)		/* WR_DONE */

/*
 * UART0 registers this file drives beyond mem.h (ESP32-S3 TRM, UART
 * chapter; offsets as in IDF's soc/uart_reg.h).
 */
#define	INTRAW	(*(volatile ulong*)(UART0+0x04))
#define	INTENA	(*(volatile ulong*)(UART0+0x0C))
#define	INTCLR	(*(volatile ulong*)(UART0+0x10))
#define	CLKDIV	(*(volatile ulong*)(UART0+0x14))
#define	CONF1	(*(volatile ulong*)(UART0+0x24))
#define	MEMCONF	(*(volatile ulong*)(UART0+0x60))

enum {
	IRxfull		= 1<<0,		/* RXFIFO_FULL */
	IRxovf		= 1<<4,		/* RXFIFO_OVF */
	IRxtout		= 1<<8,		/* RXFIFO_TOUT */
	IRx		= IRxfull|IRxovf|IRxtout,

	Conf1RxThr	= 0x3ff<<0,	/* RXFIFO_FULL_THRHD */
	Conf1ToutEn	= 1<<23,	/* RX_TOUT_EN */
	MemToutThr	= 0x3ff<<17,	/* RX_TOUT_THRHD, in bit times */

	RxThr		= 64,		/* half of the 128-byte RX FIFO */
	RxTout		= 10,		/* ~1 character of silence */

	Uart0Src	= 27,		/* ETS_UART0_INTR_SOURCE */
	Uart0Line	= 13,		/* CPU line: level 1, free (clock is 1) */

	Ringsize	= 1024,		/* console-mode RX ring (power of 2) */
};

/*
 * Raw mode (#t, devuart.c): while /dev/eia0 is open the UART carries a
 * byte stream (a 9P connection, typically) instead of the console:
 *   - RX goes to uartiq, untouched (no Ctrl-P, no touch, no echo, no kbdq);
 *   - the console output (kernel print and /dev/cons) stops going to
 *     UART0 -- it still reaches /dev/log and the screen.
 * The USB-Serial/JTAG mirror is not connected on the Sticky (the USB-C
 * goes to a CH343P bridge on UART0) and is left alone.
 */
int	uartraw;
Queue	*uartiq;
ulong	uartbaud = 115200;	/* what the IDF bootloader leaves set */
ulong	uartrxbytes, uartrxdrop, uartrxovf, uartintrs;
ulong	consrxchars;	/* console keystrokes, UART or USB (sleep.c: input) */
ulong	consrxdrop;	/* those that found the keyboard queue full */
int	uartintrok;

static uchar	rxring[Ringsize];
static ulong	rxr, rxw;		/* ring indices, free-running */

int	consslow;	/* fatalfault: wait longer for the USB endpoint */

/*
 * Console output accounting, read in /dev/logctl (klog.c's klogstat): how
 * many bytes went out, how many CPU cycles uartputc spent waiting for the
 * UART TX FIFO and for the USB endpoint, and what each kernel print
 * (kprintputs below) cost from start to end.  Cycles come from CCOUNT, so
 * they are CPU time at the current clock, whatever the clock is.
 */
ulong	uarttxbytes, uarttxdrop, usbtxdrop;
uvlong	uartwaitcyc, usbwaitcyc;
ulong	kprintn, kprintmaxcyc;
uvlong	kprintcyc;

static ulong
cyc(void)
{
	ulong c;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(c));
	return c;
}

/*
 * When no host reads the USB-Serial/JTAG endpoint (the Sticky: its USB-C
 * goes to the CH343P on UART0, the native USB pins are not wired) the
 * 64-byte endpoint fills once and stays full, and every byte used to spin
 * the whole 400-poll cap before giving up.  After one such timeout the
 * mirror is `idle': each byte looks at the endpoint ONCE and goes on.  The
 * first time the endpoint has room again (a host attached and drained it)
 * the mirror is back to normal.  The fatal path (consslow) still waits.
 */
static int	usbidle;

static void
usbputc(int c)
{
	int i, n;
	ulong t0;

	if(usbidle && !consslow){
		if((USBJ_CONF & USBJ_FREE) == 0){
			usbtxdrop++;
			return;
		}
		usbidle = 0;
	}
	n = consslow ? 2000000 : 400;
	t0 = cyc();
	for(i = 0; i < n; i++)
		if(USBJ_CONF & USBJ_FREE)
			break;
	usbwaitcyc += cyc() - t0;
	if(i == n){
		usbidle = 1;
		usbtxdrop++;
		return;
	}
	USBJ_EP1 = c & 0xff;
	USBJ_CONF = USBJ_WRDONE;
}

/*
 * The console must NEVER stall the kernel.  This loop used to be
 * `while(fifo full);` -- if the UART TX stopped draining (CTS, a stuck
 * FIFO or a bad STATUS read) any print froze the system with the line
 * half-written; that is what happened in the 63.4 hang.  Now: write to
 * USB first (USB has its own bounded wait) and then try the UART with a
 * cap; if the UART does not drain, the byte is lost instead of stalling
 * everything.
 *
 * The UART cap is short on purpose: ~2000 loop iterations (tens of us at
 * 240 MHz) cover the normal wait for one byte in the FIFO and, if TX
 * stops draining, cost ~0.1 ms -- not the ~25 ms per byte of the old
 * 2,000,000 cap, which turned a ~200-char `epd` line into ~5 s with the
 * uartkproc stuck inside print (mute console and `beat` stopped).  Losing
 * a byte is better than losing the console; USB, written first, already
 * has the line.
 */
void
uartputc(int c)
{
	int i;
	ulong t0;

	usbputc(c);
	if(uartraw)
		return;		/* the line belongs to /dev/eia0 */
	/*
	 * Wait for the TX FIFO to have space.  The loop used to be 2000
	 * iterations: with a loaded console (a 30 KB fbdump, the epd printing in
	 * the middle) the FIFO filled and the byte was DROPPED -- the RLE arrived
	 * with holes and the dump did not close the 96000 px.  1000000
	 * iterations (~10-50 ms) is short for a stuck console and enough for the
	 * FIFO to drain a few bytes at 115200 (87 us each).  See §77.7.
	 */
	if(((STATUS>>16) & 0x3ff) >= 0x7e){
		t0 = cyc();
		for(i = 0; i < 1000000; i++)
			if(((STATUS>>16) & 0x3ff) < 0x7e)
				break;
		uartwaitcyc += cyc() - t0;
		if(i == 1000000){
			uarttxdrop++;
			return;		/* UART stuck: drop the byte, do not hang */
		}
	}
	FIFO = c & 0xff;
	uarttxbytes++;
}

/*
 * Console lock: the deferred log flush (klog.c/klogconsole) and the
 * kernel print can come from different kprocs; without the lock the lines
 * mixed character by character.  `canlock' instead of `lock': print also
 * runs in trap context (splhi) and cannot block there -- if the lock is
 * held, write anyway (the case is rare and a swapped byte is better than
 * a deadlock).
 */
static Lock	uartoutlock;

static void
uartputs0(char *s, int n)
{
	while(n-- > 0){
		if(*s == '\n')
			uartputc('\r');
		uartputc(*s++);
	}
}

void
uartputs(char *s, int n)
{
	int lk;

	lk = canlock(&uartoutlock);
	uartputs0(s, n);
	if(lk)
		unlock(&uartoutlock);
}

/*
 * Second line of /dev/logctl: what the console output has cost so far.
 *   tx      bytes written to the UART TX FIFO (\r included)
 *   wait    CPU time uartputc spun with the TX FIFO full (115200 baud:
 *           87 us per byte once the 128-byte FIFO is full)
 *   usb     CPU time spent on the USB-Serial/JTAG mirror
 *   prints  kernel prints, their total and largest cost (us)
 *   drop    bytes lost: UART stuck / USB endpoint full or not read
 */
char*
uartstatstr(void)
{
	static char buf[200];
	ulong mhz;

	mhz = clockmhz > 0 ? clockmhz : 160;
	snprint(buf, sizeof buf,
		"uart: log=%s stamp=%d tx=%lud wait=%lludms usb=%lludms prints=%lud cost=%lludms max=%ludus drop=%lud/%lud\n",
		uartquiet ? "off" : "on", uartstamp, uarttxbytes, uartwaitcyc/mhz/1000, usbwaitcyc/mhz/1000,
		kprintn, kprintcyc/mhz/1000, kprintmaxcyc/mhz, uarttxdrop, usbtxdrop);
	return buf;
}

/*
 * The emergency monitor (monitor.c, docs/monitor.md) opens with Ctrl-_,
 * "monitor" and Enter, after a second in which nothing arrived and with
 * nothing behind it.  A program, a paste or a 9P reply does not send that
 * by chance, and nothing of a line typed wrong reaches a program (ptrline).
 *
 * Both who take bytes out of the FIFO call this, at splhi: the interrupt,
 * which is there when the scheduler is not, and uartgetc(), which now and
 * then gets a byte before it.  The bytes go their way all the same.
 */
enum {
	Ptrkey	= 0x1f,			/* Ctrl-_: a touch, or the monitor */
	Monquiet = 1000000,		/* us */
};
static char	monname[] = "monitor";
static int	monopened;		/* ptrline has not seen its line yet */

static int
monkey(uchar *b, int n)
{
	static ulong last;
	static int at;			/* characters of the sequence seen */
	ulong now;
	int i, quiet;

	now = clockus();
	quiet = now - last >= Monquiet;
	last = now;
	for(i = 0; i < n; i++){
		if(b[i] == Ptrkey)
			at = i == 0 && quiet;
		else if(at == 0)
			continue;
		else if(at < sizeof monname)
			at = b[i] == monname[at-1] ? at+1 : 0;
		else if(b[i] != '\r' && b[i] != '\n')
			at = 0;
		else if(i == n-1 && (STATUS & 0x3ff) == 0){
			at = 0;
			monopened = 1;
			return 1;
		}else if(b[i] == '\n')		/* after \r the \n may still come */
			at = 0;
	}
	return 0;
}

/* the monitor's keyboard: straight from the FIFO, interrupts off */
int
uartpollc(void)
{
	if((STATUS & 0x3ff) == 0)
		return -1;
	return FIFO & 0xff;
}

int
uartgetc(void)
{
	int c, s;
	uchar b;

	/* bytes the RX interrupt already took out of the FIFO */
	if(rxr != rxw){
		c = rxring[rxr & (Ringsize-1)];
		rxr++;
		return c;
	}
	/* RX FIFO count is bits 0..9 of UART_STATUS; splhi so the RX
	 * interrupt does not take the same byte between the test and the
	 * read.  This is also the whole path while the interrupt is not
	 * installed yet (boot) or never fires. */
	s = splhi();
	c = -1;
	if((STATUS & 0x3ff) != 0){
		b = c = FIFO & 0xff;
		if(monkey(&b, 1))
			monitor(nil);
	}
	splx(s);
	if(c >= 0)
		return c;
	/* USB-Serial/JTAG: bit2 = SERIAL_OUT_EP_DATA_AVAIL; reading EP1 takes
	 * the byte out of the RX FIFO.  That makes the console interactive
	 * even when the only connected port is the native USB. */
	if(USBJ_CONF & (1<<2))
		return USBJ_EP1 & 0xff;
	return -1;
}

/*
 * Time stamps on the kernel's lines, like Linux's printk: every line the
 * kernel prints (print/iprint through putstrn0 -> kprintputs) starts with
 * the time since reset, "[   12.345678] ", from the same SYSTIMER clock as
 * the `perf: boot(us desde o RST)' marks, so the two can be compared.
 * The shell's output and the echo of what is typed (/dev/cons) are NOT
 * stamped: a UART shell and the scripts that read it see the same text as
 * before.  When a kernel line starts in the middle of a program's line
 * (a prompt, say), it first ends that line, so the stamp stays at column 0.
 *
 * `uartbol' is shared by everything that writes the console text to the
 * UART; `uartkcol' says the current line was started by the kernel (its
 * print may come in pieces: "fs: /tmp=10 " then "/data=11 ").
 * "stamp off" in /dev/logctl turns it off.  Only the UART gets stamps:
 * /dev/log and the Log window keep the plain lines.
 */
int	uartstamp = 1;

/*
 * Quiet mode: the kernel's print stops going to the UART (it still goes to
 * the /dev/log ring, so `cat /dev/log' shows what was missed).  The shell
 * and the echo on /dev/cons keep working.  "uart off|on" in /dev/logctl;
 * sysinit writes the saved choice (uartlog= in /data/config) at boot.  A panic or an
 * exception turns the log back on (setpanic, trap.c), and the fatal path
 * (consslow) always prints.
 */
int	uartquiet;
static int	uartbol = 1;
static int	uartkcol;

static void
uarttrack(char *s, int n)
{
	if(n > 0)
		uartbol = s[n-1] == '\n';
}

static void
stampputs(void)
{
	char b[24], *p;
	uvlong us;
	ulong sec, frac;
	int i;

	us = perfnowus();
	sec = us / 1000000;
	frac = us % 1000000;
	p = b + sizeof b;
	*--p = 0;
	*--p = ' ';
	*--p = ']';
	for(i = 0; i < 6; i++){
		*--p = '0' + frac % 10;
		frac /= 10;
	}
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
	uartputs0(p, b + sizeof b - 1 - p);
}

/*
 * The kernel's print (port/devcons.c putstrn0 -> kprintputs).  Same
 * silencing rules as consputs; then a stamp before each new line.
 */
static void
kprintputs0(char *s, int n)
{
	char *e, *nl;
	ulong t0, dt;
	int lk;

	if(dumpquiet || kprintmute || uartraw || n <= 0)
		return;
	if(uartquiet && !consslow)
		return;
	if(!uartstamp){
		uartputs(s, n);
		uarttrack(s, n);
		uartkcol = !uartbol;
		return;
	}
	t0 = cyc();
	lk = canlock(&uartoutlock);	/* the whole print, stamps included, in one piece */
	e = s + n;
	while(s < e){
		if(!uartbol && !uartkcol){
			uartputs0("\n", 1);	/* a program's line was open */
			uartbol = 1;
		}
		if(uartbol){
			stampputs();
			uartbol = 0;
			uartkcol = 1;
		}
		nl = memchr(s, '\n', e - s);
		if(nl == nil){
			uartputs0(s, e - s);
			break;
		}
		uartputs0(s, nl + 1 - s);
		uartbol = 1;
		uartkcol = 0;
		s = nl + 1;
	}
	if(lk)
		unlock(&uartoutlock);
	dt = cyc() - t0;
	kprintn++;
	kprintcyc += dt;
	if(dt > kprintmaxcyc)
		kprintmaxcyc = dt;
}

/*
 * Local echo of the typed character (devcons.c: consoleecho -> echo).  It
 * goes ONLY to the UART: the /dev/log ring does not see what the user
 * types, only what the system prints.  Without it the console is "blind"
 * (uartpoll fills the keyboard queue directly, without going through
 * devcons's kbdputc).
 */
void
uartputsecho(char *s, int n)
{
	int lk;

	if(uartraw)
		return;
	uarttrack(s, n);
	uartkcol = 0;
	lk = canlock(&uartoutlock);
	while(n-- > 0){
		if(*s == '\n')
			uartputc('\r');
		uartputc(*s++);
	}
	if(lk)
		unlock(&uartoutlock);
}

/*
 * The console's screenputs.  Two port features silence it:
 *   dumpquiet   screen.c's fbdump is sending the framebuffer RLE through
 *               uartputs() directly, and any other text in the middle
 *               would break a token;
 *   kprintmute  klog.c's deferred console (klogconsole(0)): the text still
 *               goes to the /dev/log ring and klogconsole(1) replays it.
 *               This also holds back the programs' /dev/cons output,
 *               which the ring does not keep.
 */
static void
consputs(char *s, int n)
{
	if(dumpquiet || kprintmute || uartraw)
		return;
	uartputs(s, n);
	if(n > 0){
		uarttrack(s, n);
		uartkcol = 0;
	}
}

void
uartinstall(void)
{
	screenputs = consputs;
	kprintputs = kprintputs0;
	consoleechoputs = uartputsecho;
	/* the /dev/log ring is fed by putstrn0 (only the kernel print, not
	 * programs writing to /dev/cons) */
	consolelogputs = klogputs;
	if(kbdq == nil)
		kbdq = qopen(2*1024, 0, nil, nil);
	qnoblock(kbdq, 1);
}

/*
 * RX interrupt: empty the hardware FIFO (128 bytes, ~11 ms at 115200)
 * as soon as it is half full or the line goes quiet, so a busy kernel
 * no longer loses input between two polls.  In raw mode the bytes go
 * straight to uartiq (qproduce is interrupt-safe and wakes the reader);
 * otherwise to rxring, which uartpoll() drains for the console.
 *
 * Runs at level 1 with the interrupted process possibly holding any
 * lock: nothing here may print or lock() (see intr.c).
 */
static void
uartintr(Ureg *ur, void*)
{
	uchar buf[128];
	int i, n;

	uartintrs++;
	if(INTRAW & IRxovf)
		uartrxovf++;
	n = 0;
	while((STATUS & 0x3ff) != 0 && n < sizeof buf)
		buf[n++] = FIFO;
	INTCLR = IRx;
	if(n == 0)
		return;
	uartrxbytes += n;
	if(monkey(buf, n))
		monitor(ur);
	if(uartraw && uartiq != nil){
		if(qproduce(uartiq, buf, n) < 0)
			uartrxdrop += n;
		return;
	}
	if(rxw - rxr + n > Ringsize){
		uartrxdrop += n;
		return;
	}
	for(i = 0; i < n; i++)
		rxring[(rxw+i) & (Ringsize-1)] = buf[i];
	rxw += n;
}

/*
 * Route UART0 to a level-1 CPU line and enable the RX interrupts.  Called
 * from the uart kproc, i.e. once the scheduler runs: before that the boot
 * polls, as it always did.
 */
static void
uartintrinit(void)
{
	int s;

	s = splhi();
	CONF1 = (CONF1 & ~(Conf1RxThr)) | RxThr | Conf1ToutEn;
	MEMCONF = (MEMCONF & ~MemToutThr) | (RxTout<<17);
	INTCLR = IRx;
	INTENA |= IRx;
	splx(s);
	if(intrroute(Uart0Src, Uart0Line) < 0){
		INTENA &= ~IRx;
		print("uart: intrroute failed, RX by polling\n");
		return;
	}
	intrenable(Uart0Line, uartintr, nil, 0);
	uartintrok = 1;
}

/*
 * Raw mode on/off (devuart.c).  Turning it on drops whatever the console
 * ring still holds so a 9P stream does not start with stray keystrokes.
 */
void
uartrawmode(int on)
{
	int s;

	if(on){
		if(uartiq == nil)
			uartiq = qopen(8*1024, 0, nil, nil);
		else{
			qreopen(uartiq);
			qflush(uartiq);	/* qreopen keeps what the last session left */
		}
		s = splhi();
		rxr = rxw;
		while((STATUS & 0x3ff) != 0)
			USED(FIFO);
		uartraw = 1;
		splx(s);
	}else{
		uartraw = 0;
		if(uartiq != nil)
			qhangup(uartiq, nil);
	}
}

/*
 * Write n bytes as they are (no \n -> \r\n): the raw-mode output path.
 * When the 128-byte TX FIFO is full the process sleeps a tick instead of
 * spinning, so a long 9P reply does not hold the whole kernel.
 */
long
uartrawwrite(uchar *p, long n)
{
	long i;

	for(i = 0; i < n; i++){
		while(((STATUS>>16) & 0x3ff) >= 0x7e)
			tsleep(&up->sleep, return0, nil, 1);
		FIFO = p[i];
	}
	return n;
}

/*
 * Change the baud rate keeping the clock source the bootloader chose:
 * the divider is scaled by uartbaud/baud, in 1/16ths (CLKDIV integer part
 * in bits 0..11, fraction in 20..23).  The TX FIFO is drained first so
 * the bytes in flight do not go out at the wrong speed.
 */
int
uartsetbaud(ulong baud)
{
	ulong div16;
	int i;

	if(baud < 1200 || baud > 5000000)
		return -1;
	for(i = 0; i < 100 && ((STATUS>>16) & 0x3ff) != 0; i++)
		tsleep(&up->sleep, return0, nil, 1);
	div16 = ((CLKDIV & 0xfff) << 4) | ((CLKDIV >> 20) & 0xf);
	div16 = (uvlong)div16 * uartbaud / baud;
	if(div16 < 16 || (div16 >> 4) > 0xfff)
		return -1;
	CLKDIV = (div16 >> 4) | ((div16 & 0xf) << 20);
	uartbaud = baud;
	return 0;
}

/*
 * Kernel process that drains UART0 into the keyboard queue: from the
 * interrupt's ring when the RX interrupt is on, straight from the FIFO
 * otherwise.  It also carries the heartbeat and the epd watchdog.
 *
 * Press Ctrl-P to dump the framebuffer (RLE) at any time; there is also an
 * automatic FBDUMPMS dump after boot, in main.c.  Ctrl-_ starts a touch
 * (ptrline), or opens the monitor (monkey).
 */
void
uartkproc(void *arg)
{
	USED(arg);
	uartintrinit();
	while(waserror())	/* no memory for a key, say; the console goes on */
		iprint("uart: %s\n", up->env->errstr);
	for(;;){
		uartpoll();
		/*
		 * Sleep a clock tick instead of delay(2)+sched(): with the
		 * clock running, the busy delays of the polling kprocs were
		 * most of the CPU and the Dis VM got the crumbs.  RX has
		 * its interrupt; this loop only drains and runs the checks.
		 */
		tsleep(&up->sleep, return0, nil, 10);
		healthrun();	/* health.c: the scheduler runs */
		beatcheck();	/* beat.c: the heartbeat rides on this loop */
		/*
		 * Watchdog of the epd refresh: if the panel kproc got stuck in a phase
		 * (BUSY that never falls, SPI2 stuck), abort.  It runs here because this
		 * kproc wakes every ~2 ms and does not depend on the epd itself.
		 */
		epdwatch();
	}
}

/*
 * A touch sent by the host: Ctrl-_, then "x y b" and a newline, in pixels
 * of the logical screen, b=1 pressed and b=0 released.  The host makes a tap
 * of two lines (scripts/stickyctl.py).  It enters where touch.c delivers
 * what the GT911 reports, so it needs no shell open; the chip, its bus and
 * the mapping of the glass are not in the way, nor tested.
 */
static void
ptrline(char *s)
{
	static int lastb;
	char *e;
	int i, v[3], w, h;

	if(strcmp(s, monname) == 0){
		if(!monopened)
			print("uart: the monitor opens after a second of silence\n");
		monopened = 0;
		return;
	}
	for(i = 0; i < nelem(v); i++){
		v[i] = strtoul(s, &e, 10);
		if(e == s)
			break;
		s = e;
	}
	if(screenfb(&w, &h) == nil)
		w = h = 0;
	if(i != nelem(v) || *s != 0 || v[0] < 0 || v[0] >= w || v[1] < 0 || v[1] >= h
	|| (v[2] != 0 && v[2] != 1)){
		print("uart: bad touch (x y b, screen %dx%d)\n", w, h);
		return;
	}
	mousetrack(v[2], v[0], v[1], 0);
	if(v[2] != lastb)
		print("uart: touch %s %d %d\n", v[2]? "down": "up", v[0], v[1]);
	lastb = v[2];
}

/*
 * One console character, if it belongs to a touch: all until the newline,
 * so what is left of a bad line does not run in a shell.
 */
static int
ptrchar(int c)
{
	static char buf[24];
	static int n, on;

	if(c == Ptrkey){
		on = 1;
		n = 0;
		return 1;
	}
	if(!on)
		return 0;
	if(c != '\n' && c != '\r'){
		if(n < sizeof buf-1)
			buf[n++] = c;
		else
			buf[0] = '?';	/* too long: a bad touch */
		return 1;
	}
	on = 0;
	buf[n] = 0;
	ptrline(buf);
	return 1;
}

/*
 * Drain UART0 RX into the devcons keyboard queue.  In raw mode the
 * interrupt hands the bytes to /dev/eia0; only if it is not installed
 * does the poll feed uartiq instead.
 *
 * It must not wait for whoever reads the keyboard: the same process feeds
 * the watchdog and watches the panel.  A key that does not fit (nobody read
 * the ~1000 before it) is dropped, counted and not echoed.
 */
void
uartpoll(void)
{
	static int full;
	uchar buf[128];
	int c, n, s;

	if(uartraw){
		if(uartintrok || uartiq == nil)
			return;
		s = splhi();
		for(n = 0; n < sizeof buf && (STATUS & 0x3ff) != 0; n++)
			buf[n] = FIFO;
		splx(s);
		if(n > 0){
			uartrxbytes += n;
			if(qproduce(uartiq, buf, n) < 0)
				uartrxdrop += n;
		}
		return;
	}
	if(kbdq == nil)
		return;
	while((c = uartgetc()) >= 0){
		/* Ctrl-P: dump the framebuffer as RLE (does not reach the shell/wm) */
		if(c == 0x10){
			fbdump();
			continue;
		}
		consrxchars++;
		if(ptrchar(c))
			continue;
		if(qlen(kbdq) == 0)
			full = 0;
		if(!qputbyte(kbdq, c)){
			if(!full)
				print("uart: nobody reads the keyboard: keys dropped\n");
			full = 1;
			consrxdrop++;
			continue;
		}
		consoleecho(c);		/* local echo (respects raw mode) */
	}
}
