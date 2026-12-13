/*
 * Tela do ESP32-S3: framebuffer em RAM, 8 bpp GREY8 400x240 no QEMU.
 * No hardware sera' o painel e-ink 800x480 2bpp; o flushmemscreen copia
 * para o painel (aqui e' no-op).
 *
 * O framebuffer e' ALOCADO na hora em que o device draw e' aberto, e nao
 * estatico em .bss: 96 KB de .bss a menos viram 96 KB de pool.  Num boot
 * so' de console (sem Draw) ele nem chega a ser alocado.  No silicio o
 * .bss e o pool disputam os mesmos 412 KB de D/IRAM (ver mem.h), entao
 * isso e' dinheiro.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include <draw.h>
#include <memdraw.h>
#include <memlayer.h>
#include "screen.h"

enum {
	W = 400,
	H = 240,
	/* 8 KB de folga depois dos pixels: protege os globais do kernel de
	 * escritas que passem do fim da tela (investigacao do crash do wm). */
	SLACK = 8*1024,
};

static uchar *framebuf;

/* O framebuffer fica em endereco fixo, fora do pool:
 *   - com PSRAM: 0x3C800000 (os 128 KB reservados antes do pool);
 *   - sem PSRAM: no topo da DRAM, logo abaixo da pilha.
 * main.c desconta esse tamanho de conf.npage1 so' no caso sem PSRAM. */
ulong
screenmemsize(void)
{
	return PGROUND(W*H + SLACK);
}

void
screeninit(void)
{
	if(framebuf != nil)
		return;
	if(psramok)
		framebuf = (uchar*)PSRAM_FB;
	else
		framebuf = (uchar*)(DRAM_TOP - KSTACK_RESERVE - screenmemsize());
	/*
	 * O libmemlayer compoe janelas escrevendo direto na imagem da tela
	 * (memlhide/memlexpose) e nao avisa ninguem.  Num port softscreen o
	 * atraso e' so' de exibicao; aqui o framebuffer E' o painel, entao o
	 * hook marca o epd na hora -- era o "abrir o Log nao aparece" (§61.8.1).
	 */
	memlscreenflush = flushmemscreen;
}

uchar*
attachscreen(Rectangle *r, ulong *chan, int *d, int *width, int *softscreen)
{
	static int inited;

	if(!inited){
		inited = 1;
		memimageinit();		/* memopaque, memwhite, memblack, ... */
	}
	screeninit();
	memset(framebuf, 0xAA, W*H);	/* marca de teste */
	r->min = Pt(0, 0);
	r->max = Pt(W, H);
	*chan = GREY8;
	*d = 8;
	*width = (W*8/8 + 3)/4;	/* largura em palavras de 32 bits */
	*softscreen = 0;
	print("attachscreen: fb=%p r=[0 0][%d %d] chan=%lux depth=%d width=%d soft=%d\n",
		framebuf, W, H, *chan, *d, *width, *softscreen);
	return framebuf;
}

/*
 * Agora o painel e-ink de verdade (epd.c): nao da' para copiar 96 KB por
 * draw para um controlador que leva ~1,2 s por refresh.  O flush so'
 * marca o framebuffer como sujo; o kproc do painel espera o desenho
 * ficar quieto e manda uma imagem so'.  Sem painel (QEMU, probe falhou)
 * a marca e' inofensiva e o comportamento antigo continua.
 */
void
flushmemscreen(Rectangle r)
{
	static int nflush;

	if(++nflush <= 5 || (nflush % 200) == 0)
		print("flush#%d r=%R (e-ink)\n", nflush, r);
	epdmarkdirty(r.min.x, r.min.y, r.max.x, r.max.y);
}

/*
 * O framebuffer GREY8 400x240 e o do devdraw; o driver do painel le' por
 * aqui para ampliar para 800x480.  nil se o Draw nunca foi aberto.
 */
uchar*
screenfb(int *w, int *h)
{
	*w = W;
	*h = H;
	return framebuf;
}

void
getcolor(ulong i, ulong *r, ulong *g, ulong *b)
{
	*r = *g = *b = i & 0xff;
}

int
setcolor(ulong i, ulong r, ulong g, ulong b)
{
	USED(i, r, g, b);
	return 1;
}

void
blankscreen(int i)
{
	USED(i);
}

void
cursorenable(void)
{
}

void
cursordisable(void)
{
}

/*
 * Despeja o framebuffer pelo console em RLE, para inspecao/conversao em
 * PNG (scripts/fbdump2png.py).  O dump cru em hex (96000 bytes -> 200 KB
 * de texto) travava o console a 115200; com RLE o fundo cinza e as areas
 * chapadas viram poucos tokens.
 *
 *   FBSTART <w> <h>
 *   <n>x<hex> <n>x<hex> ...      (n em decimal, hex com 2 digitos)
 *   FBEND
 *
 * Ha dois gatilhos: Ctrl-P no console (uartpoll intercepta antes da fila
 * de teclado, ver uart.c) e um dump automatico FBDUMPMS ms apos o boot
 * (kproc em main.c).
 */
#define RLEMAX 4096

/*
 * Enquanto o RLE esta' saindo, `dumpquiet' corta o console de todo mundo
 * (print() do kernel e o fd 1 dos programas, ambos em putstrn0): um
 * "mesa: refresh ..." ou um "epd: r#..." no meio de um token nao e' so'
 * ruido, ele QUEBRA o RLE (`60024842x00' no lugar de `6x00').  Os tokens
 * do dump saem por uartputs(), que nao passa por putstrn0.
 * Vale so' durante o dump (Ctrl-P/FBDUMPMS/teste) -- ver §77.
 */
int	dumpquiet;

static void
fbdumpraw(char *s, int n)
{
	uartputs(s, n);
}

void
fbdump(void)
{
	int i, n, col, distinct, aa;
	void (*savelog)(char*, int);
	uchar v;
	int seen[256];
	char tok[32];		/* "FBSTART 400 240\n" = 16; 16 truncava e colava a 1a linha */

	if(framebuf == nil){
		print("fbdump: sem framebuffer (Draw nunca foi aberto)\n");
		return;
	}
	/*
	 * O dump e' um despejo de teste (Ctrl-P): nao entra no anel do
	 * /dev/log, senao (a) os ~100 KB de tokens expulsam o log de boot
	 * de 16 KB e (b) uma janela do Log aberta mostra o proprio dump em
	 * vez do console.  O UART continua vendo tudo.
	 */
	savelog = consolelogputs;
	consolelogputs = nil;
	beatquiet = 1;		/* nem a linha beat: no meio do RLE */
	/* resumo textual: serve de prova mesmo sem decodificar o RLE */
	memset(seen, 0, sizeof seen);
	aa = 0;
	for(i = 0; i < W*H; i++){
		seen[framebuf[i]] = 1;
		if(framebuf[i] == 0xAA)
			aa++;
	}
	for(distinct = 0, i = 0; i < 256; i++)
		distinct += seen[i];
	print("fb: %dx%d chan=GREY8 valores=%d aa=%d/%d\n",
		W, H, distinct, aa, W*H);

	/*
	 * Fecha o console ANTES do FBSTART e deixa o que ja' estava em voo
	 * terminar: um "kbd: ... teclado on" de outro kproc entrando no
	 * meio do cabecalho desalinha o RLE inteiro.  O atraso e' o tempo
	 * de um print de ~40 caracteres na UART.
	 */
	dumpquiet = 1;
	delay(30);
	col = 0;
	snprint(tok, sizeof tok, "FBSTART %d %d\n", W, H);
	fbdumpraw(tok, strlen(tok));
	for(i = 0; i < W*H; i += n){
		v = framebuf[i];
		for(n = 1; i+n < W*H && n < RLEMAX && framebuf[i+n] == v; n++)
			;
		snprint(tok, sizeof tok, "%dx%.2ux ", n, v);
		fbdumpraw(tok, strlen(tok));
		col += 8;
		if(col > 64){
			fbdumpraw("\n", 1);
			col = 0;
		}
	}
	if(col != 0)
		fbdumpraw("\n", 1);
	fbdumpraw("FBEND\n", 6);
	dumpquiet = 0;
	consolelogputs = savelog;
	beatquiet = 0;
}
