/*
 * A UART of the ESP32-S31, UART1 or 2, by interrupts: 8 bits, no parity, no flow
 * control, clocked by the crystal.  UART0 is the console (machine.c).
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"

#define	UART(o)		REG32(uart.base+(o))
#define	UARTCLK(n)	CLKRST(0x88+4*(n))

enum {
	Xtal		= 40000000,

	/* UARTCLK */
	Clksys		= 1<<0,
	Clkapb		= 1<<1,
	Rstcore		= 1<<2,
	Rstapb		= 1<<3,
	Clkcore		= 1<<7,			/* source 0, the crystal, by one */

	Fifo		= 0x00,
	  Fifolen	= 128,
	Intst		= 0x08,
	Intena		= 0x0C,
	Intclr		= 0x10,
	  Irxfull	= 1<<0,
	  Itxempty	= 1<<1,
	  Irxovf	= 1<<4,
	  Irxtout	= 1<<8,
	Clkdiv		= 0x14,			/* and a fraction, in 16ths */
	  Fracshift	= 20,
	Status		= 0x1C,
	Conf0		= 0x20,
	  C8n1		= 3<<2 | 1<<4,
	  Crxrst	= 1<<22,
	  Ctxrst	= 1<<23,
	Conf1		= 0x24,
	  Rxfull	= 48,			/* of the FIFO, to interrupt */
	  Txempty	= 32,
	Tout		= 0x64,
	  Toutbits	= 20,			/* idle line, in bits */
	Update		= 0x98,

	Ringlen		= 8*1024,		/* a power of 2 */
};

static struct {
	ulong	base;
	uchar	ring[Ringlen];
	ulong	ri, wi;
	ulong	lost;
	void	(*wake)(void);			/* at interrupt level */
	uchar	*tp, *te;			/* what is left to send */
	Rendez	tr;
} uart;

/* these registers live in the other clock domain */
static void
update(void)
{
	UART(Update) = 1;
	while(UART(Update) & 1)
		;
}

static void
uartintr(void)
{
	ulong st, b;
	int n;

	st = UART(Intst);
	UART(Intclr) = st;
	if(st & Irxovf)
		uart.lost++;
	n = 0;
	while(UART(Status) & 0xff){
		b = UART(Fifo);
		if(uart.wi - uart.ri < Ringlen)
			uart.ring[uart.wi++ % Ringlen] = b;
		else
			uart.lost++;
		n++;
	}
	if(n > 0)
		uart.wake();
	if(st & Itxempty){
		n = Fifolen - (UART(Status)>>16 & 0xff);
		while(uart.tp < uart.te && n-- > 0)
			UART(Fifo) = *uart.tp++;
		if(uart.tp >= uart.te){
			UART(Intena) &= ~Itxempty;
			wakeup(&uart.tr);
		}
	}
}

void
uartbaud(int baud)
{
	ulong d;

	d = (Xtal<<4)/baud;
	UART(Clkdiv) = d>>4 | (d&0xf)<<Fracshift;
	update();
}

void
uartinit(int port, int tx, int rx, int baud, void (*wake)(void))
{
	uart.base = 0x2038A000 + 0x1000*port;
	uart.wake = wake;
	UARTCLK(port) = Clksys|Clkapb|Clkcore|Rstcore|Rstapb;
	UARTCLK(port) = Clksys|Clkapb|Clkcore;
	UART(Intena) = 0;
	uartbaud(baud);
	UART(Conf0) = C8n1|Crxrst|Ctxrst;
	update();
	UART(Conf0) = C8n1;
	UART(Tout) = Toutbits<<2 | 1;
	update();
	UART(Conf1) = Txempty<<8 | Rxfull;

	gpioin(rx);
	gpiosignal(rx, Siguart(port));
	gpioout(tx, Siguart(port));

	UART(Intclr) = ~0;
	intrenable(Srcuart0+port, uartintr);
	UART(Intena) = Irxfull|Irxtout|Irxovf;
}

int
uartcount(void)
{
	return uart.wi - uart.ri;
}

/* what has arrived, up to n bytes; one process reads */
int
uartread(uchar *p, int n)
{
	int i;

	for(i = 0; i < n && uart.ri != uart.wi; i++)
		*p++ = uart.ring[uart.ri++ % Ringlen];
	return i;
}

/* bytes, or times the FIFO overran */
ulong
uartlost(void)
{
	return uart.lost;
}

static int
sent(void *a)
{
	USED(a);
	return uart.tp >= uart.te;
}

/* one process at a time; returns with the last bytes still in the FIFO */
void
uartwrite(uchar *p, int n)
{
	int s;

	s = splhi();
	uart.tp = p;
	uart.te = p+n;
	UART(Intena) |= Itxempty;
	splx(s);
	sleep(&uart.tr, sent, nil);
}
