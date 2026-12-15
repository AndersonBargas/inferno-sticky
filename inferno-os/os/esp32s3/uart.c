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

static void
usbputc(int c)
{
	int i;

	for(i = 0; i < 400; i++)
		if(USBJ_CONF & USBJ_FREE)
			break;
	if(i == 400)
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
	/* RX FIFO count is bits 0..7 of UART_STATUS */
	if((STATUS & 0xff) != 0)
		return FIFO & 0xff;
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
	if(dumpquiet || kprintmute)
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
 * Kernel process that drains UART0 into the keyboard queue.  With no UART
 * interrupt it runs cooperatively: poll, short delay and sched() to yield
 * the CPU to the shell.
 *
 * Press Ctrl-P to dump the framebuffer (RLE) at any time; there is also an
 * automatic FBDUMPMS dump after boot, in main.c.
 */
void
uartkproc(void *arg)
{
	USED(arg);
	for(;;){
		uartpoll();
		delay(2);
		sched();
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
 * Drain UART0 RX into the devcons keyboard queue.
 */
void
uartpoll(void)
{
	int c;

	if(kbdq == nil)
		return;
	while((c = uartgetc()) >= 0){
		char ch = c;

		/* Ctrl-P: dump the framebuffer as RLE (does not reach the shell/wm) */
		if(c == 0x10){
			fbdump();
			continue;
		}
		qwrite(kbdq, &ch, 1);
		consoleecho(c);		/* local echo (respects raw mode) */
	}
}
