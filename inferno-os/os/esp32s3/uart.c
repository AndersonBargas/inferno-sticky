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
 *   - RX goes to uartiq, untouched (no Ctrl-P, no echo, no kbdq);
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
int	uartintrok;

static uchar	rxring[Ringsize];
static ulong	rxr, rxw;		/* ring indices, free-running */

int	consslow;	/* fatalfault: wait longer for the USB endpoint */

static void
usbputc(int c)
{
	int i, n;

	n = consslow ? 2000000 : 400;
	for(i = 0; i < n; i++)
		if(USBJ_CONF & USBJ_FREE)
			break;
	if(i == n)
		return;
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
	for(i = 0; i < 1000000; i++)
		if(((STATUS>>16) & 0x3ff) < 0x7e)
			break;
	if(i == 1000000)
		return;			/* UART stuck: drop the byte, do not hang */
	FIFO = c & 0xff;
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

void
uartputs(char *s, int n)
{
	int lk;

	lk = canlock(&uartoutlock);
	while(n-- > 0){
		if(*s == '\n')
			uartputc('\r');
		uartputc(*s++);
	}
	if(lk)
		unlock(&uartoutlock);
}

int
uartgetc(void)
{
	int c, s;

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
	if((STATUS & 0x3ff) != 0)
		c = FIFO & 0xff;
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
}

void
uartinstall(void)
{
	screenputs = consputs;
	consoleechoputs = uartputsecho;
	/* the /dev/log ring is fed by putstrn0 (only the kernel print, not
	 * programs writing to /dev/cons) */
	consolelogputs = klogputs;
	if(kbdq == nil)
		kbdq = qopen(2*1024, 0, nil, nil);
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
uartintr(Ureg*, void*)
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
		print("uart: intrroute falhou, RX por polling\n");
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
 * automatic FBDUMPMS dump after boot, in main.c.
 */
void
uartkproc(void *arg)
{
	USED(arg);
	uartintrinit();
	for(;;){
		uartpoll();
		/*
		 * Sleep a clock tick instead of delay(2)+sched(): with the
		 * clock running, the busy delays of the polling kprocs were
		 * most of the CPU and the Dis VM got the crumbs.  RX has
		 * its interrupt; this loop only drains and runs the checks.
		 */
		tsleep(&up->sleep, return0, nil, 10);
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
 * Drain UART0 RX into the devcons keyboard queue.  In raw mode the
 * interrupt hands the bytes to /dev/eia0; only if it is not installed
 * does the poll feed uartiq instead.
 */
void
uartpoll(void)
{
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
		char ch = c;

		/* Ctrl-P: dump the framebuffer as RLE (does not reach the shell/wm) */
		if(c == 0x10){
			fbdump();
			continue;
		}
		consrxchars++;
		qwrite(kbdq, &ch, 1);
		consoleecho(c);		/* local echo (respects raw mode) */
	}
}
