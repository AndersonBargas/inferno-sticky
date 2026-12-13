/*
 * Console over UART0, polled.  No interrupts yet: enough to see the kernel
 * say hello, and later to host the 8250-like devuart/cons driver.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

extern void	fbdump(void);	/* screen.c: dump RLE do framebuffer */

void	(*screenputs)(char*, int);

#define	STATUS	(*(volatile ulong*)UART_STATUS)
#define	FIFO	(*(volatile ulong*)UART_FIFO)

/*
 * USB-Serial/JTAG (0x60038000).  O bootloader da IDF nesta placa foi
 * configurado com CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y, entao
 * o ROM/bootloader aparecem no USB nativo, mas o nosso kernel so'
 * escrevia no UART0 (GPIO43/44) -- invisivel se a unica porta ligada for
 * o USB.  Espelhamos cada byte aqui.  Se o host nao estiver lendo, o FIFO
 * de 64 bytes enche; a espera e' limitada e o byte e' descartado (o
 * console nunca pode parar o kernel por causa do USB).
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
 * O console NUNCA pode travar o kernel.  Antes este laco era
 * `while(fifo cheio);` -- se o TX do UART parasse de drenar (CTS, FIFO
 * travada ou leitura de STATUS ruim) qualquer print congelava o sistema
 * com a linha pela metade; foi o que aconteceu no travamento de 63.4.
 * Agora: escreve no USB primeiro (o USB tem espera propria e limitada) e
 * depois tenta o UART com teto; se o UART nao drenar, o byte e' perdido em
 * vez de travar tudo.
 *
 * O teto do UART e' curto de proposito: ~2000 voltas do laco (dezenas de
 * us a 240 MHz) cobrem a espera normal de um byte no FIFO e, se o TX
 * parar de drenar, custam ~0,1 ms -- nao os ~25 ms por byte do teto
 * antigo de 2.000.000, que transformavam uma linha `epd` de ~200 chars em
 * ~5 s com o uartkproc preso dentro do print (console mudo e `beat`
 * parado).  Perder um byte e' melhor que perder o console; o USB, escrito
 * antes, ja' tem a linha.
 */
void
uartputc(int c)
{
	int i;

	usbputc(c);
	/*
	 * Espera a FIFO de TX ter espaco.  O laco era 2000 voltas: com o
	 * console carregado (um fbdump de 30 KB, o epd imprimindo no meio)
	 * a FIFO enche e o byte era DESCARTADO -- o RLE chegava com
	 * buracos e o dump nao fechava os 96000 px.  1000000 de voltas
	 * (~10-50 ms) e' curto para um console travado e suficiente para a
	 * FIFO drenar alguns bytes a 115200 (87 us cada).  Ver §77.7.
	 */
	for(i = 0; i < 1000000; i++)
		if(((STATUS>>16) & 0x3ff) < 0x7e)
			break;
	if(i == 1000000)
		return;			/* UART travado: perde o byte, nao trava */
	FIFO = c & 0xff;
}

/*
 * Lock do console: o despejo do log adiado (klog.c/klogconsole) e o print
 * do kernel podem sair de kprocs diferentes; sem o lock as linhas se
 * misturavam caractere a caractere.  `canlock' em vez de `lock': o print
 * tambem roda em contexto de trap (splhi) e nao pode bloquear ali -- se o
 * lock estiver preso, escreve assim mesmo (o caso e' raro e um byte
 * trocado e' melhor que um deadlock).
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
	/* USB-Serial/JTAG: bit2 = SERIAL_OUT_EP_DATA_AVAIL; ler EP1 tira
	 * o byte do FIFO de RX.  Assim o console tambem e' interativo
	 * quando a unica porta ligada e' o USB nativo. */
	if(USBJ_CONF & (1<<2))
		return USBJ_EP1 & 0xff;
	return -1;
}

/*
 * Eco local do caractere digitado (devcons.c: consoleecho -> echo).  Vai
 * SO' para o UART: o anel do /dev/log nao ve' o que o usuario digita, so'
 * o que o sistema imprime.  Sem isto o console fica "cego" (o uartpoll
 * enche a fila de teclado direto, sem passar pelo kbdputc do devcons).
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

void
uartinstall(void)
{
	screenputs = uartputs;
	consoleechoputs = uartputsecho;
	/* o anel do /dev/log e' alimentado pelo putstrn0 (so' print do
	 * kernel, nao a escrita dos programas no /dev/cons) */
	consolelogputs = klogputs;
	if(kbdq == nil)
		kbdq = qopen(2*1024, 0, nil, nil);
}

/*
 * Processo de kernel que drena o UART0 para a fila de teclado.  Sem
 * interrupcao de UART, ele roda cooperativamente: poll, delay curto e
 * sched() para ceder a CPU ao shell.
 *
 * Tecle Ctrl-P para despejar o framebuffer (RLE) a qualquer momento; ha
 * tambem um dump automatico FBDUMPMS apos o boot, em main.c.
 */
void
uartkproc(void *arg)
{
	USED(arg);
	for(;;){
		uartpoll();
		delay(2);
		sched();
		beatcheck();	/* beat.c: a batida pega carona neste laco */
		/*
		 * Watchdog do refresh do epd: se o kproc do painel ficou
		 * parado numa fase (BUSY que nao desce, SPI2 travado), aborta.
		 * Roda aqui porque este kproc acorda a cada ~2 ms e nao
		 * depende do proprio epd.
		 */
		epdwatch();
	}
}

/*
 * Drena o RX do UART0 para a fila de teclado do devcons.
 */
void
uartpoll(void)
{
	int c;

	if(kbdq == nil)
		return;
	while((c = uartgetc()) >= 0){
		char ch = c;

		/* Ctrl-P: despeja o framebuffer em RLE (nao chega ao shell/wm) */
		if(c == 0x10){
			fbdump();
			continue;
		}
		qwrite(kbdq, &ch, 1);
		consoleecho(c);		/* eco local (respeita o modo raw) */
	}
}
