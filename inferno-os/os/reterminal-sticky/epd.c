/*
 * Seeed reTerminal Sticky e-ink panel: SSD1677, 800x480, 4 tones
 * (2 bpp), bit-banged SPI on GPIOs 13/14/15/16/17/18.
 *
 * The controller is NOT an SSD168x/UC81xx: it is the SSD1677 (newer units
 * may ship an SSD2677, which has no SDO and answers 0x07 to the REV
 * command).  The identification and init sequence came from the Sticky's
 * own MicroPython driver (carlosperate/micropython-reterminal-sticky,
 * lib/drivers/display/ssd1677 + tests/common/panel_log.py, which records
 * the exact bytes seen on silicon) and match the "Seeed_GFX2" quoted in
 * Seeed's docs.  See docs/port-plan.md §56.
 *
 * Pins (Seeed "Hardware Overview" + micropython pins.csv):
 *
 *   SCK  GPIO13   MOSI/SDI GPIO14   CS  GPIO15   DC  GPIO16
 *   RST  GPIO17   BUSY     GPIO18   EN  GPIO47 (panel rail)
 *   SD_EN GPIO10  SD_CS    GPIO8
 *
 * Two hardware details that cost hours if forgotten:
 *
 *   1. The panel only shows an image with the SD card **powered and
 *      deselected** (SD_EN=1, SD_CS=1).  It is what MicroPython's
 *      board_init.c does before anything else.
 *   2. The bus is shared with the SD card; CS stays high outside
 *      transfers, otherwise the card listens (and the panel does not).
 *
 * Bit-bang vs SPI2: until round 62 the frame went out by bit-bang (24 GPIO
 * writes per byte).  Measured on silicon in round 63: 337 ms for the 96 KB,
 * against 1.23 s for the grey waveform -- it is money, and that is why
 * SPI2 (FSPI) became the default path (EPDSPI=1, with a fallback driven by
 * BUSY).  No DMA: the CPU FIFO at 10 MHz already moves the frame in ~80 ms
 * and needs neither descriptors nor cache coherence with PSRAM.
 *
 * Four-tone format: the SSD1677 uses TWO 1-bpp RAM planes (0x24 "new" and
 * 0x26 "old"), not a packed 2-bpp buffer.  The MicroPython driver defines
 * the levels as (bits in 0x24, bits in 0x26):
 *
 *   level 0 (black)       -> 1,1
 *   level 1 (dark grey)   -> 1,0
 *   level 2 (light grey)  -> 0,1
 *   level 3 (white)       -> 0,0
 *
 * Inferno's framebuffer is GREY8 400x240; each pixel becomes 2x2 on the
 * panel and the level is v>>6 (uniform quantisation).  The wm background
 * (0x77) falls on level 1, black on 0 and white on 3.
 *
 * Fallback: if the probe does not recognise an SSD1677 or BUSY times out,
 * the panel is left untouched, `epdok=0` and the boot continues
 * (shell/wm/PSRAM as before).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

/*
 * Configuracao de performance (round 63).  Tudo tem fallback:
 *
 *   EPDSPI=1       manda o frame pelo SPI2 (FSPI) por hardware, modo 0,
 *                  10 MHz, FIFO da CPU -- no lugar do bit-bang.  O init e
 *                  o probe continuam no bit-bang; se o hardware nao
 *                  responder (USR nao limpa, ou o BUSY nao sobe depois do
 *                  0x20 no primeiro refresh), o driver volta ao bit-bang
 *                  sozinho e repete o refresh.  EPDSPI=0 forca o bit-bang.
 *   EPDUS=1        esperas pelo SYSTIMER (10/50 ms do datasheet valendo de
 *                  verdade) no lugar do laco de delay() do clock.c.
 *   EPDQUIET=ms    janela de silencio antes de mandar a imagem: o wm faz
 *                  uma acao em varios draws, e um refresh por draw seria
 *                  pior que esperar.  100 ms com o relogio real.
 *   EPDSKIPFILL=1  pula FILL_OLD/FILL_NEW depois do primeiro init: as duas
 *                  RAM planes sao reescritas inteiras em cada refresh, e
 *                  cada fill custa um BUSY.
 */
#ifndef EPDSPI
#define EPDSPI	1
#endif
#ifndef EPDUS
#define EPDUS	1
#endif
#ifndef EPDQUIET
#define	EPDQUIET	150	/* silencio base (ms) antes de mandar a imagem */
#endif
#ifndef EPDIDLEMS
#define	EPDIDLEMS	1500	/* quiet time before the deferred power-off */
#endif
/*
 * Quiet time before a clean that is due.  The clean is a visible flash:
 * the glass goes white and the same image comes back.  At 1.5 s it went off
 * in the pauses of someone typing, 4 times in 3 minutes on the Sticky
 * (2026-12-22: "the old image keeps coming and going"), so it now waits
 * for a real pause, or for a change that repaints a good part of the
 * screen anyway (EPDCLEANPCT).  /dev/epdctl "cleanidle N" changes it.
 */
#ifndef EPDCLEANMS
#define	EPDCLEANMS	5000
#endif
/*
 * The quiet window restarts at every flush, so a client that draws faster
 * than it (typing, a page that ticks) used to hold the image back until it
 * stopped: 2-5 s on the Sticky (field log, 2026-12).  Past EPDMAXWAIT ms
 * since the first drawing not yet shown, the refresh goes with what there
 * is.  /dev/epdctl "maxwait N" changes it, 0 = no limit.
 */
#ifndef EPDMAXWAIT
#define	EPDMAXWAIT	500
#endif
/*
 * A clean (or the recovery of an unknown panel) that could not be done at
 * a quiet moment is tried again this much later: the battery guard reads a
 * charge that is refreshed once a minute.
 */
#define	EPDSHOWNMAX	60000	/* longest wait of "shown N", ms */
#define	EPDSHOWNPOLL	20
#ifndef EPDRETRYMS
#define	EPDRETRYMS	60000
#endif
#ifndef EPDWIN
#define	EPDWIN	0	/* 1: mono partials send only the changed rows (left text broken on the glass, 2026-12-16) */
#endif
#ifndef EPDQUIETMAX
#define	EPDFBW	(BOARD_PANEL_W/scrscale)	/* logical framebuffer (screen.c) */
#define	EPDFBH	(BOARD_PANEL_H/scrscale)
#define	EPDQUIETMAX	400	/* teto do silencio aprendido (63.4: o
				 * usuario preferiu 400 a 900) */
#endif
#ifndef EPDSKIPFILL
#define EPDSKIPFILL	1
#endif
#ifndef EPDNOSKIP
#define EPDNOSKIP	0	/* 1 = nunca pula refresh por hash identico */
#endif
#ifndef EPDPARTIAL
#define EPDPARTIAL	0	/* 1 = partial mono (0x22=0xFC) quando a
				 * mudanca e' toda em preto/branco */
#endif
/*
 * EPDFAST=1: the boot init with the minimum waits measured so far.  Every
 * value it changes is a wait the panel data sheet or the vendor sequence
 * asks for in ms; the defaults below are the conservative ones.  The cuts
 * are: the delay(100) calibration probe, the power-rail wait, the reset
 * pulses and the BUSY idle window (which samples in real ms instead of
 * delay() units).  Only the glass confirms the panel still starts clean:
 * QEMU cannot show a too-short booster or reset.
 */
#ifndef EPDFAST
#define	EPDFAST	0
#endif

/*
 * EPDDITHER=1 (with EPDPARTIAL): a change that sends pixels to grey no
 * longer forces the 1.2 s grey waveform.  The mono partial draws the two
 * greys as a fixed 2x2 pattern of panel pixels (dark grey: checkerboard;
 * light grey: one black pixel in four), the way e-readers do their fast
 * mode.  At 235 ppi the pattern reads as grey.  Opening, closing and
 * moving a window over the wm's grey background, a titlebar losing focus
 * and Tk's grey bevels all used to cost a flashing grey full; they are
 * now ~0.5 s partials.  The periodic clean (a grey full when the screen
 * goes quiet) still paints true greys again.  EPDDITHER=0 is the old rule.
 */
#ifndef EPDDITHER
#define EPDDITHER	1
#endif
/* a partial that changes more than this % of the pixels is a full */
#ifndef EPDAREAPCT
#define EPDAREAPCT	75
#endif

/*
 * When the glass needs the grey clean (the 1.2 s flashing full).
 *
 * The mono partial leaves residue on the pixels it drives, and the residue
 * builds up on a pixel that is driven again and again (typing over the same
 * line, a page that redraws one bar every second).  A pixel driven once or
 * twice shows nothing.  Rounds 77-85 counted partials instead: 5 small or 10
 * large ones and the clean was due.  That flashed the screen with nothing on
 * it to clean.  The 2026-12-19 field log: opening and closing the menu 4
 * times (the same 2043 pixels each time) or paging through Virgil 6-9
 * times earned a clean, which flashed at the first 1.5 s pause, several
 * times a minute of use; the tray clock alone (one small partial a
 * minute) flashed an idle Sticky every ~5 minutes.  No ghost on the glass
 * in any of them (owner: "full refreshes even standing still").
 *
 * 63.3 then counted only per-pixel wear, and the same evening the whole
 * screen washed out to grey after 40 partials of typing in the Shell
 * (photo, 2026-12-19 23:23): the fade is global, it comes from the number
 * of partials the panel ran, not only from the pixels they drove.  But a
 * partial of a few dozen pixels (the tray clock: 29-63 px) does not fade
 * it in practice: the old 5-minute idle cleans had nothing to clean.
 *
 * It does, only more slowly than anyone looked.  Every partial scans the
 * whole glass, whatever it changes: after 20 of a small block, with the
 * waveform that leaves the still pixels at 0 V, the black nobody redrew
 * was weaker (photo, 2026-12-24) and a clean brought it back.  So all of
 * them count, with a limit of their own (EPDPARTALL).
 *
 * So the clean is due when
 *   - EPDPARTMAX partials of at least EPDFADEPX changed pixels ran since
 *     the last grey full, or
 *   - EPDPARTALL partials of any size did, the clock's too, or
 *   - EPDWEARPM per mille of the frame has been driven EPDWEARK times or
 *     more (a real area of worn pixels), or
 *   - one pixel has been driven EPDWEARCAP times (a small spot that keeps
 *     changing, e.g. the clock's minute digit: some hours apart).
 * The due clean then waits for the first of
 *   - a change of at least EPDCLEANPCT % of the pixels (a page, a window):
 *     the clean takes the place of that partial and reads as a page turn;
 *   - the screen quiet for EPDCLEANMS;
 *   - EPDPARTCAP more partials, for a page that never goes quiet.
 */
#ifndef EPDPARTMAX
#define EPDPARTMAX	10	/* real partials (>= EPDFADEPX px) before a clean */
#endif
#ifndef EPDFADEPX
#define EPDFADEPX	200	/* smaller partials do not count for EPDPARTMAX */
#endif
/*
 * 20 is what the owner judged on the glass and found good, at VCOM -1.5 V
 * (2026-12-24); more was not tried.  /dev/epdctl "cleanevery N" changes it; 0 = small partials do not count.
 */
#ifndef EPDPARTALL
#define EPDPARTALL	20	/* partials of any size before a clean */
#endif
#ifndef EPDWEARK
#define EPDWEARK	10	/* partials on one pixel before it counts as worn */
#endif
#ifndef EPDWEARPM
#define EPDWEARPM	20	/* worn pixels (per mille of the frame) for a clean */
#endif
#ifndef EPDWEARCAP
#define EPDWEARCAP	240	/* one pixel driven this often: clean anyway (<= 255) */
#endif
/*
 * The clean that is due waits for the screen to go quiet, but a page
 * that redraws every second (Virgil's Board, with the microphone's
 * level) never goes quiet: 88 partials in a row on the Sticky, the
 * screen fading until the page closed.  Past this many partials after
 * the clean became due, it goes now, in place of the next partial.
 */
#ifndef EPDPARTCAP
#define EPDPARTCAP	14	/* 24 in all, as Sticky OS */
#endif
#ifndef EPDCLEANPCT
#define EPDCLEANPCT	10
#endif

#define	EPDVER	"63.8"		/* marca no log: qual build esta' no silicio */

/* SPI2 = FSPI (host 1 do IDF), na base dos perifericos do S3 */
enum {
	SYSBASE		= 0x600C0000,
	SYSPERICLKEN0	= 0x18,		/* SYSTEM_PERIP_CLK_EN0 */
	SYSPERICLKEN1	= 0x1C,
	SYSPERICRSTEN0	= 0x20,

	SPIBASE		= 0x60024000,
	SPICMD		= 0x00,
	SPICTRL		= 0x08,
	SPICLOCK	= 0x0C,
	SPIUSER		= 0x10,
	SPIUSER1	= 0x14,
	SPIUSER2	= 0x18,
	SPIMSDLEN	= 0x1C,
	SPIMISC		= 0x20,
	SPICLKGATE	= 0xE8,
	SPIW0		= 0x98,

	SPIUSR		= 1UL<<24,	/* dispara; o hardware limpa no fim */
	SPIUPDATE	= 1UL<<23,	/* sincroniza os regs com o dominio do SPI */
	SPIUSRMOSI	= 1UL<<27,

	SPI2CLKEN	= 1<<6,		/* SYSTEM_PERIP_CLK_EN0 / RST_EN0 */
	SPI2DMACLKEN	= 1<<22,	/* SYSTEM_PERIP_CLK_EN1 (DMA nao usado) */

	FSPICLKOUT	= 101,		/* soc/gpio_sig_map.h */
	FSPIDOUT	= 103,
	SIGGPIOOUT	= 256,		/* OUT_SEL = GPIO simples (bit-bang) */

	/* 80 MHz / (pre+1) / (n+1): 10 MHz -> pre=1, n=8, h=4, l=8 */
	SPICLKDIV	= (7<<12)|(3<<6)|7,
	SPIFIFO		= 64,		/* 16 palavras de 32 bits */

	GPIOOUTSEL	= 0x554,	/* GPIO_FUNC0_OUT_SEL_CFG + 4*pino */
};

enum {
	/* GPIO (soc/esp32s3/register/soc/gpio_reg.h): pinos 32..48 ficam
	 * no segundo banco (out1/enable1). */
	GPIOBASE	= 0x60004000,
	GOUT		= 0x04,
	GOUT_W1TS	= 0x08,
	GOUT_W1TC	= 0x0C,
	GOUT1_W1TS	= 0x14,
	GOUT1_W1TC	= 0x18,
	GEN_W1TS	= 0x24,
	GEN_W1TC	= 0x28,
	GEN1_W1TS	= 0x30,
	GEN1_W1TC	= 0x34,
	GIN		= 0x3C,

	/* IO_MUX: pad n = base + 4 + 4*n (mesma convencao do psram.c) */
	IOMUXBASE	= 0x60009000,
	IOMUXREG	= 4,
	IFUN_PD		= 1<<7,
	IFUN_PU		= 1<<8,
	IFUN_IE		= 1<<9,
	IFUN_DRV_S	= 10,
	IMCU_SEL_S	= 12,
	IFUNC_GPIO	= 1,	/* no S3 a funcao 1 do IO_MUX e' GPIO */

	PSCK	= BOARD_EPD_SCK,
	PMOSI	= BOARD_EPD_MOSI,
	PCS	= BOARD_EPD_CS,
	PDC	= BOARD_EPD_DC,
	PRST	= BOARD_EPD_RST,
	PBUSY	= BOARD_EPD_BUSY,
	PSD_CS	= BOARD_SD_CS,
	PSD_EN	= BOARD_SD_EN,
	PEPD_EN	= BOARD_EPD_EN,

	/* painel */
	PANELW	= BOARD_PANEL_W,
	PANELH	= BOARD_PANEL_H,
	ROWBYTES = PANELW/8,	/* 100 bytes por linha, por plano */
	PLANESZ	= ROWBYTES*PANELH,	/* 48000 bytes por plano */

	/* comando REV: 0x07 = SSD2677 (nao tem SDO, responde no SDA);
	 * 0x00/0xFF = ninguem dirigiu o SDA, tipico do SSD1677 */
	CREV	= 0x70,
	REV_SSD2677 = 0x07,

	/* tempos em ms (delay() e' um laco ocupado, ver clock.c) */
	PWRMS	= 100,		/* delay() e' um laco ocupado (clock.c): */
	RSTMS	= 50,		/* 50 unidades ja' dao dezenas de ms */
	INITWAIT = 1000,	/* ms: fills de ~16 ms; 1 s ja' e' folga */
	GREYWAIT = 15000,	/* teto do parcial/power-off (nao usado no grey) */
	BUSYMAX	= 3000,		/* ms: waveform grey mede 1,22 s; 3 s e' o teto */
	MONOMAX	= 5500,		/* ms: the 0xF7 full (1.7 s; 3.5 s on a similar panel); epdwatch gives up at 6 s */

	/* SYSTIMER: base do tempo real deste driver (16 MHz, ver §61).
	 * Cuidado: UNIT0_VALUE_LO/0x44 e' um valor *congelado* -- so' muda
	 * quando o firmware dispara um snapshot em UNIT0_OP (bit 30) e
	 * espera VALUE_VALID (bit 29).  E o modulo so' conta com
	 * SYSTIMER_CLK_EN (CONF bit 31) ligado; no Sticky ele vem DESLIGADO
	 * (CONF lido = 0x46000000), o que fez a primeira instrumentacao
	 * medir zero. */
	SYSTIMER = 0x60023000,
	STCONF		 = 0x00,	/* CLK_EN bit31, UNIT0_WORK_EN bit30 */
	STUNIT0_OP	 = 0x04,	/* UPDATE bit30 (W), VALUE_VALID bit29 */
	STUNIT0_VALUE_HI = 0x40,
	STUNIT0_VALUE_LO = 0x44,
	STTICKUS	 = 16,		/* 16 ticks por us */
	STCLKEN		 = 1UL<<31,
	STWORKEN	 = 1UL<<30,
	STUPDATE	 = 1UL<<30,
	STVALID		 = 1UL<<29,
};

#define	SCKMASK		(1UL<<PSCK)
#define	MOSIMASK	(1UL<<PMOSI)
#define	CSMASK		(1UL<<PCS)
#define	DCMASK		(1UL<<PDC)
#define	RSTMASK		(1UL<<PRST)

#define	W1TS(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))
#define	W1TC(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))
#define	SCK_HI()	W1TS(GOUT_W1TS, SCKMASK)
#define	SCK_LO()	W1TC(GOUT_W1TC, SCKMASK)
#define	MOSI_HI()	W1TS(GOUT_W1TS, MOSIMASK)
#define	MOSI_LO()	W1TC(GOUT_W1TC, MOSIMASK)
#define	CS_LO()		W1TC(GOUT_W1TC, CSMASK)
#define	CS_HI()		W1TS(GOUT_W1TS, CSMASK)
#define	DC_LO()		W1TC(GOUT_W1TC, DCMASK)
#define	DC_HI()		W1TS(GOUT_W1TS, DCMASK)
#define	RST_LO()	W1TC(GOUT_W1TC, RSTMASK)
#define	RST_HI()	W1TS(GOUT_W1TS, RSTMASK)

#define	SPIR(r)		(*(volatile ulong*)(SPIBASE+(r)))
#define	SPIW(r, v)	(*(volatile ulong*)(SPIBASE+(r)) = (v))
#define	SYSR(r)		(*(volatile ulong*)(SYSBASE+(r)))
#define	SYSW(r, v)	(*(volatile ulong*)(SYSBASE+(r)) = (v))
#define	GPIOOUTSEL(p)	(*(volatile ulong*)(GPIOBASE+GPIOOUTSEL+4*(p)))

int	epdok;			/* painel inicializado e respondendo */
static int epdn;		/* numero de refreshes */
static int hadfb;		/* a frame reached the glass */
static ulong lastfbfnv;		/* its hash; only while there is no shadow */
static Rendez epdr;		/* acorda o kproc quando ha' desenho novo */
static volatile int epdgen;	/* cada flushmemscreen incrementa */
static int epdlast;		/* ultima geracao ja' enviada (so' o kproc) */
static volatile int epdshown;	/* the glass has every drawing up to this epdgen */

/*
 * Contadores do caminho flush -> refresh (round 77).  O beat mostra
 * esses numeros: se `draw' cresce e `flush' fica em 0, o desenho nao
 * chegou na tela (a Mesa ainda compoe no image fora da tela); se `flush'
 * cresce e `ref' nao, o refresh esta' sendo pulado (hash) ou o kproc do
 * painel nao esta' rodando -- as duas hipoteses do relatorio.
 */
ulong	epdflushcalls;		/* epdmarkdirty (flushmemscreen) chamado */
ulong	epdflushnoepd;		/* ... com epdok=0 (painel fora) */
ulong	epdskiphash;		/* refresh pulado: frame identico ao anterior */
ulong	epdskipaa;		/* ... framebuffer ainda e' a marca 0xAA */
ulong	epdskipnofb;		/* ... sem framebuffer (Draw fechado) */
ulong	epdrefstart;		/* refreshes iniciados (dorefresh entrou) */
ulong	epdrefdone;		/* refreshes concluidos (BUSY baixou; round 82:
				 * e' o que o `lateinit' espera para o touch e os
				 * sensores nao disputarem o primeiro frame) */

/* SPI por hardware (FSPI/SPI2), com fallback para o bit-bang */
static int spihw;		/* 1 = mandando pelo SPI2 */
static int spifallback;		/* ja' caiu para bit-bang alguma vez */
static int spius;		/* 1 = esperas pelo SYSTIMER */
static ulong spibytes;		/* bytes ja' enviados pelo SPI2 */
static ulong spitestus;		/* custo de 96000 B no autoteste (us) */
static int spierr;		/* transferencia pelo SPI2 falhou */
static int spiprovoked;		/* ja' houve um refresh que provou o SPI2 */


/*
 * Instrumentacao (round 63): sem interrupcao de timer no port, o unico
 * relogio confiavel e' o SYSTIMER do SoC (UNIT0, 16 MHz).  Ele ja' vem
 * ligado do bootloader; `epdclockok=0' (QEMU que nao emule, ou CONF
 * zerado) faz todo mundo cair em 0 us e o driver segue como antes.
 *
 * As medidas respondem as tres perguntas do round: quanto custa o
 * bit-bang dos 96 KB, quanto custa o waveform (espera de BUSY) e quantos
 * refreshes cada acao do usuario dispara.
 */
static int epdclockok;
static ulong epdbootus;		/* nowus() no fim do epdinit (t=0 do log) */
static ulong epdt0;		/* inicio do refresh corrente */
static int epdinrefresh;	/* refresh() esta' rodando */
static int ndirty;		/* flushmemscreen desde o ultimo refresh */
static int ndirtyinref;		/* ... e quantos chegaram durante o refresh */
static int dirtyr[4];		/* uniao dos retangulos sujos (x0 y0 x1 y1) */
static int nbadr;		/* retangulos invalidos descartados */
static ulong tfirstdirty;	/* nowus() do primeiro dirty da serie */
static ulong tlastdirty;	/* nowus() do dirty mais recente */
static int quietit;		/* voltas do laco na espera de silencio */
static ulong maxgapus;		/* maior intervalo entre dois flushes da rajada */
static int ngap150, ngap400;	/* intervalos acima de 150 ms e 400 ms */
static ulong prevdirtyus;	/* nowus() do ultimo flush (persiste no refresh) */
static ulong blastus;		/* gap entre a rajada anterior e esta: e' o que
				 * diz se um silencio maior juntaria as duas */
static int epdquiet = EPDQUIET;	/* alvo atual do silencio (aprendido) */
/*
 * Alvo BASE do silencio (round 83).  O perfil de energia escolhe (250 ms
 * no economico, 150 no equilibrado, 100 no desempenho) e o aprendizado do
 * epdkproc soma por cima ate' EPDQUIETMAX.  epdsetquiet() reinicia o alvo
 * atual no valor pedido -- trocar de perfil nao pode esperar o
 * relaxamento de 100 em 100 ms.
 */
static int epdquietbase = EPDQUIET;

void
epdsetquiet(int ms)
{
	if(ms < 20)
		ms = 20;
	if(ms > EPDQUIETMAX)
		ms = EPDQUIETMAX;
	epdquietbase = ms;
	epdquiet = ms;
}
static int epdsplit;		/* o refresh anterior teve continuacao */
int	epdmaxwait = EPDMAXWAIT;	/* ms; /dev/epdctl "maxwait N" */
static int quietcap;		/* this refresh was started by epdmaxwait */

/*
 * Which waveform the fulls (boot, cleans, recovery) use:
 *   1  the panel's black and white full, 0x22=0xF7 at the real temperature
 *      (1.7 s).  Greys go out as the dither pattern, so the glass only
 *      holds black and white, the two states the mono partial knows.
 *   0  the 4-grey one, 0x22=0xD7 with the temperature forced to 0x67
 *      (1.2 s), the only one until 2026-12-24.
 * The 4-grey waveform is not a clearing one: it expects a white glass, and
 * over another image it leaves that image showing through and the levels
 * short.  Cleaning with it, the screen was grey and dirty again a few
 * partials later.  The other firmwares for this panel (Seeed's driver,
 * Sticky OS, the MicroPython one) clean with 0xF7, and let no partial run
 * after a grey image before a black and white full; so does this driver
 * now (glassgrey).  The grey one is left for the sleep screen, which stays
 * for hours, after a 0xF7 that clears the glass, and for "dither off".
 * Both planes carry the image and 0x21 is 0, as SolarOS, Sticky OS and the
 * MicroPython driver send it.  With 0x21=0x40 (2: "full bypass", the first
 * version of this) the controller reads 0x26 as all zeros, and one of the
 * two colours takes another row of the waveform.
 * /dev/epdctl "full mono|bypass|grey".
 */
#ifndef EPDFULLMONO
#define	EPDFULLMONO	1
#endif
int	epdfullmono = EPDFULLMONO;

/* /dev/epdctl "fadetest N": see fadestep() */
static int fadeleft;
static int wipeleft;		/* "wipe N": see wipe() */
static int fademax;
static int glassgrey;		/* the glass holds a 4-grey image: no partial over it */

int	epdcleanms = EPDCLEANMS;	/* /dev/epdctl "cleanidle N" */

void
epdsetcleanidle(int ms)
{
	if(ms < EPDIDLEMS)
		ms = EPDIDLEMS;
	if(ms > 60000)
		ms = 60000;
	epdcleanms = ms;
}

int	epdpartall = EPDPARTALL;	/* /dev/epdctl "cleanevery N" */

/* 0 = only the partials of EPDFADEPX or more count */
void
epdsetcleanevery(int n)
{
	if(n < 0)
		n = 0;
	if(n > 1000)
		n = 1000;
	epdpartall = n;
}

/* 0 = no limit */
void
epdsetmaxwait(int ms)
{
	if(ms < 0)
		ms = 0;
	if(ms > 10000)
		ms = 10000;
	epdmaxwait = ms;
}



/*
 * What is kept of a frame is what the panel can show: the 2-bit level of
 * each pixel (v>>6), 4 pixels to a byte, the left one in the high bits,
 * the rows LEVWORDS(w) words apart.  A plane has the same order, so 16
 * pixels go through the row builder in one word.  The two widths there
 * are, 400 and 800, are whole words (screensetscale).
 */
#define	LEVWORDS(w)	((w)/16)
#define	DITBYTES(w)	((w)/8)
static ulong *prevfb;		/* levels of the last frame shown */
/*
 * EPDDITHER: one bit per framebuffer pixel (bit 7 = left), 1 when the
 * glass shows the pixel's grey as the dither pattern (painted by a mono
 * partial) instead of the true grey of a grey full.  It tells the row
 * builder which panel pixels are black and which white under that pixel.
 */
static uchar *dithfb;
int	epddither = EPDDITHER;	/* /dev/epdctl "dither on|off" */
/*
 * There was a "reinforcing" partial here, every few partials: every black
 * or white pixel coded as a transition to the level it already had, to
 * bring the contrast back.  It did the opposite.  It pushes a pixel the
 * same way each time, which charges the glass: after 24 of them in a row
 * the blacks were light grey, and one full clean did not bring them back
 * (Sticky, photos of 2026-12-24).  Do not drive a pixel to where it is.
 */
/*
 * Inverse pre-pass before the grey clean (owner, 2026-12-19, after the dark
 * sleep screen still showed the taskbar's ghost: "SolarOS shows the
 * inverted image quickly and then the final one; the inverse throws the
 * pixels to the total opposite of what they will be").  Only for the
 * "clean" that wm/power asks before the sleep screen (owner: "just the
 * switch to the rest screen; the rest follows the driver's good
 * practice"); the partial-count and idle cleans stay a plain grey full.
 * A fast mono
 * partial drives every pixel to the opposite of its final bit (greys as
 * their dither pattern), then the grey full paints the final image from
 * there.  Each pixel crosses the whole range, so what the partials left
 * on the glass is wiped instead of showing through.  ~0.6 s more per
 * clean.
 *
 * The first refresh of a boot gets it too.  The glass keeps the image from
 * before the reset, which nothing here knows, and one grey full to white
 * leaves it showing through: the keyboard open when the kernel crashed was
 * still there a minute into the next boot (Sticky, 2026-12-22).
 */
#ifndef EPDINVCLEAN
#define EPDINVCLEAN	1
#endif
int	epdinvclean = EPDINVCLEAN;
static int invthis;		/* this refresh starts with the inverse pre-pass */
ulong	epdinvpasses;
static ulong *snapfb;		/* levels of the frame of the current refresh */
static int prevok;
/*
 * What one refresh did.  Only Rfull and Rpart put the frame on the glass:
 * the shadow (prevfb, lastfbfnv) and the wear bookkeeping are committed
 * there and nowhere else.
 */
enum {
	Rfail = -1,	/* transfer, BUSY or abort: the panel is unknown */
	Rskip,		/* nothing was sent */
	Rpart,		/* mono partial, confirmed */
	Rfull,		/* grey full, confirmed */
};
/*
 * The glass and the controller RAM may not be what the shadow says: set
 * before the first byte of every refresh and cleared when it is confirmed.
 * While it is set nothing is skipped and nothing goes out as a partial:
 * the next refresh is a whole grey full.
 */
static int panelunk;
ulong	epdfails;		/* refreshes that did not complete */
/*
 * Windowed partial (EPDWIN): the controller RAM is in sync (0x24 == 0x26
 * everywhere) after a mono partial whose window was copied back into
 * 0x26.  Then the next mono partial only needs the changed rows: the
 * pixels outside the window are equal in both planes and the mono LUT
 * does not drive them.  A grey full leaves the two grey bit planes, which
 * differ, so the partial after it sends the whole frame.  `epdwarm' says
 * the last refresh ended cleanly and the controller was not reset since:
 * the windowed partial skips reset + softinit (~90 ms) and relies on the
 * RAM being kept, which a hardware reset might not do.
 */
static int ramsync;
static int epdwarm;
/*
 * The partial's waveform.
 *   1  "pulse", our own: only the pixels that change get a voltage, the
 *      others stay at VSS from the first frame to the last.  This is how
 *      SolarOS drives this panel.
 *   0  "otp", the panel's own fast one (0x22=0xFC), the only one until
 *      2026-12-24.  It spoils the pixels it leaves alone: after a clean the
 *      blacks are solid, and some partials later the ones nobody redrew are
 *      blotchy (photos of the Sticky).
 * /dev/epdctl "partial pulse|otp".
 */
#ifndef EPDPULSE
#define EPDPULSE	1
#endif
int	epdpulse = EPDPULSE;
static int lutok;		/* our waveform is in the controller */
/*
 * Deferred work (EPDIDLEMS without a flush): after a mono partial the
 * high voltage stays on (`hvon') so a burst of partials does not pay the
 * ~170 ms power-off each time, and the periodic grey clean that a run of
 * partials earns (`cleandue') waits for the user to stop instead of
 * flashing the glass in the middle of typing.  The kproc does the
 * first after EPDIDLEMS of quiet and the second after epdcleanms.
 */
static int hvon;
static int cleandue;		/* cleared only by a completed grey full */
static int epdforceclean;
static int idlems = EPDIDLEMS;	/* quiet time before the next epdidle() */
static int cleanwait;		/* and how much longer for a clean that is due */
/*
 * /dev/epdctl "clean": the next refresh is a full whatever it changes.
 * "clean grey" is the one wm/power asks for before the sleep screen, so
 * the mascot goes on clean glass and in true greys.  Only there: no
 * partial runs over true greys, so the refresh after it is a full too,
 * and with the plain "clean" doing it that was the clock's next minute.
 */
static int epdcleannext;	/* 1: black and white; 2: "clean grey", true greys */
ulong	epdidleoffs, epdidlecleans;
ulong	epdwinrefs, epdwinrows;		/* windowed partials, rows sent */
static int lastpart;		/* o ultimo refresh foi partial */
static uchar *wearfb;		/* partials that drove each pixel since the last grey full; a byte each */
static int nworn;		/* pixels with wearfb >= EPDWEARK */
static int wearhot;		/* some pixel reached EPDWEARCAP */
static int npartdue;		/* partials since the clean became due (EPDPARTCAP) */
static int npartrun;		/* partials since the last grey full (log only) */
static int npartfade;		/* partials >= EPDFADEPX since the last grey full */
static int npartall;		/* partials of any size since then */
static ulong epdcleans;		/* cleans completed, asked by wear or by epdctl */
static ulong lastoffus;		/* custo do power-off do partial */
static int lastnchg;		/* pixels que mudaram no ultimo partial */

/*
 * Low-battery guard (BATGUARD=1, baseline session).
 *
 * The grey full waveform is the expensive one on the battery: 1.22 s of
 * high voltage vs ~0.3 s for the mono partial.  On a weak battery that
 * current spike is exactly when the rail collapses (the owner saw
 * rst:0x1 POWERON with a low pack).  The guard reads the *cached* state of
 * charge (bqpct, refreshed once a minute by bqbeat() in bq27220.c and
 * by every /dev/battery read -- so there is no I2C here) and, below BATLOW, keeps the
 * partial instead of forcing the periodic grey cleaning.  A change that
 * really needs grey (a pixel going to a mid tone) still gets its full
 * refresh: painting it partially would leave the wrong tone on the glass.
 */
#if BATGUARD
#ifndef BATLOW
#define BATLOW	15
#endif
static int batlowrun;		/* partial kept while low (cleanup deferred) */
static int batlowfull;		/* full refreshes that were unavoidable */
#endif

/* the guard holds back a clean that is not needed to show the image */
static int
batlow(void)
{
#if BATGUARD
	return bqpct >= 0 && bqpct < BATLOW;
#else
	return 0;
#endif
}

/*
 * Fase do refresh + abort: o kproc do epd avisa em que passo esta' e o
 * watchdog (kproc "beat", main.c) aborta um refresh que passe de 6 s.
 * Sem isso, um BUSY que nunca desce (ou um SPI2 travado) congela o
 * sistema inteiro -- escalonamento cooperativo (travamento de 63.4).
 */
enum {
	PH_IDLE, PH_SLEEP, PH_QUIET, PH_HASH, PH_INIT, PH_PLANES,
	PH_UPDATE, PH_WAVE, PH_OFF, PH_LOG,
};
volatile int epdphase;
volatile int epdabort;
ulong epdphaseus;
static int epdnabort;

static char *phasename[] = {
	"idle", "sleep", "silence", "hash", "init", "planes",
	"update", "wave", "poweroff", "log",
};
static ulong quietus;		/* ... e quanto tempo real isso custou */
static ulong lwus;		/* duracao do ultimo waitidle() */
static char *lwname;		/* qual BUSY era */
static ulong lwwakes;		/* voltas do laco de waitidle */
static ulong resetus;		/* custo do reset() (RST low+high) */
/*
 * epdinit() cost per stage, in us, measured with the SYSTIMER it just
 * calibrated.  Printed once at the end of the init as a single line, so
 * the UART cost of the prints does not contaminate a stage.
 */
static ulong epdclockus;		/* clockprobe: the delay() calibration */
static ulong delay1us;		/* measured cost of delay(1), the unit */
static ulong swus;		/* custo do SW reset + BUSY */
static ulong filloldus;		/* custo do FILL_OLD + BUSY */
static ulong fillnewus;		/* custo do FILL_NEW + BUSY */
static ulong lastrefend;	/* nowus() no fim do ultimo refresh */

/*
 * Congela o contador do UNIT0 em UNIT0_VALUE_HI/LO.  Devolve 0 se o
 * snapshot ficou valido.  Sem isso os registradores de valor nao mudam
 * nunca (foi o que aconteceu na prof1).
 */
static int
stsamp(void)
{
	volatile ulong *op;
	int i;

	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			return 0;
	return -1;
}

/*
 * Tempo em microssegundos desde o boot (wrap de 32 bits a cada ~71 min;
 * usince() usa diferencas, entao nao importa).  Custa um snapshot do
 * SYSTIMER (~1 us), caro so' para o laco do bit-bang -- que nao usa isso.
 */
static ulong
nowus(void)
{
	static ulong last;
	ulong v;

	if(!epdclockok)
		return last;
	if(stsamp() == 0){
		/*
		 * LO alone divided by 16 wraps every 2^28 us (268 s), and
		 * the differences below are taken modulo 2^32: after the
		 * first wrap every usince() was ~-268 s and the quiet wait
		 * never ended (the "flush sem refresh" stall, ~4.5 min after
		 * boot).  Bits 4..35 of the 52-bit counter are the real us.
		 */
		v = (*(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_HI) << 28) |
			(*(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_LO) >> 4);
		last = v;
	}
	return last;
}

/*
 * Microseconds since t.  The counter is 32 bits (it wraps every ~71.6
 * min) and the difference is taken modulo 2^32, so it survives the wrap;
 * but as an int it went NEGATIVE once t was more than 2^31 us (35.8 min)
 * old.  Every t here is a nowus() of the past, so a "negative" delta is
 * an old one: it saturates.  Before this, a screen left alone for 36 to
 * 71 min (awake, or in a light sleep, where the SYSTIMER may keep
 * counting) had usince(lastrefend) < 0: quietover() never saw the panel
 * idle and the next refresh waited until the delta turned positive
 * again, up to 35.8 min -- the Sticky that took "minutes to wake" after
 * hours asleep, with the sleep screen still on the glass.
 */
static int
usince(ulong t)
{
	ulong d;

	d = nowus() - t;
	if(d > 0x7FFFFFFFUL)
		return 0x7FFFFFFF;
	return (int)d;
}

static void
phase(int p)
{
	epdphase = p;
	epdphaseus = nowus();
}


/*
 * Espera ms milissegundos de verdade.  Com o SYSTIMER medido, 1 ms e' 1 ms
 * (o delay() do clock.c e' ~5 ms por unidade no silicio, §57.9.1); sem ele,
 * cai no laco antigo -- o QEMU nao emula o contador.
 */
static void
epdms(int ms)
{
	ulong t;
	long i;

	if(!spius){
		delay(ms);
		return;
	}
	t = nowus();
	/* o cap cobre o caso do SYSTIMER parar no meio (senao trava aqui) */
	for(i = 0; usince(t) < ms*1000 && i < 20000000L && !epdabort; i++)
		;
}

static uchar*
iomux(int pin)
{
	return (uchar*)(IOMUXBASE + IOMUXREG + 4*pin);
}

static void
gpioenable(int pin, int on)
{
	if(pin < 32){
		if(on)
			W1TS(GEN_W1TS, 1UL<<pin);
		else
			W1TC(GEN_W1TC, 1UL<<pin);
	}else{
		if(on)
			W1TS(GEN1_W1TS, 1UL<<(pin-32));
		else
			W1TC(GEN1_W1TC, 1UL<<(pin-32));
	}
}

static void
gpioout(int pin, int v)
{
	if(pin < 32){
		if(v)
			W1TS(GOUT_W1TS, 1UL<<pin);
		else
			W1TC(GOUT_W1TC, 1UL<<pin);
	}else{
		if(v)
			W1TS(GOUT1_W1TS, 1UL<<(pin-32));
		else
			W1TC(GOUT1_W1TC, 1UL<<(pin-32));
	}
}

/*
 * Configura o pad como GPIO.  ie=1 deixa a entrada ligada (para ler
 * BUSY/SDA); pu=1 liga o pull-up interno.  Saida: MCU_SEL=1, drive 3.
 */
static void
gpioconf(int pin, int ie, int pu)
{
	volatile ulong *r;
	ulong v;

	r = (volatile ulong*)iomux(pin);
	v = *r;
	v &= ~(7UL<<IMCU_SEL_S);
	v |= (ulong)IFUNC_GPIO<<IMCU_SEL_S;
	v &= ~(3UL<<IFUN_DRV_S);
	v |= 3UL<<IFUN_DRV_S;
	v &= ~(IFUN_IE|IFUN_PU|IFUN_PD);
	if(ie)
		v |= IFUN_IE;
	if(pu)
		v |= IFUN_PU;
	*r = v;
	gpioenable(pin, !ie);
}

/*
 * SPI2 (FSPI) por hardware: modo 0, 1 linha (so' MOSI), MSB first, sem
 * cmd/addr/dummy, clock de 10 MHz.  O CS/DC continuam GPIO -- e' o que
 * deixa cmd()/cmddata() iguais nos dois caminhos.  Os dados vao pela
 * FIFO da CPU (64 bytes por transferencia), sem DMA: 96000 B a 10 MHz
 * custam ~77 ms e o DMA economizaria so' uma fracao disso, com o custo
 * de descritores e coerencia de cache (o framebuffer mora na PSRAM).
 *
 * Se o USR nao limpar (modulo sem clock, registrador errado) ou o BUSY
 * nao subir no primeiro refresh (roteamento errado dos pinos), o driver
 * volta ao bit-bang sozinho.
 */

/* Espera um bit de SPI_CMD (USR/UPDATE) limpar; -1 se travou. */
static int
spiwait(ulong bit)
{
	int i;

	for(i = 0; i < 1000000; i++){
		if((SPIR(SPICMD) & bit) == 0)
			return 0;
		if(epdabort)
			break;
	}
	return -1;
}

/* Envia n <= 64 bytes pela FIFO; 0 ok, -1 travou. */
static int
spihwchunk(uchar *p, int n)
{
	int i;
	ulong w;

	for(i = 0; i < n; i += 4){
		w = p[i];
		if(i+1 < n)
			w |= (ulong)p[i+1]<<8;
		if(i+2 < n)
			w |= (ulong)p[i+2]<<16;
		if(i+3 < n)
			w |= (ulong)p[i+3]<<24;
		SPIW(SPIW0 + i, w);
	}
	SPIW(SPIMSDLEN, n*8 - 1);
	SPIW(SPICMD, SPIUPDATE);
	if(spiwait(SPIUPDATE) < 0)
		return -1;
	SPIW(SPICMD, SPIUSR);
	if(spiwait(SPIUSR) < 0)
		return -1;
	spibytes += n;
	return 0;
}

static int
spihwwrite(uchar *p, int n)
{
	int k;

	while(n > 0){
		k = n > SPIFIFO ? SPIFIFO : n;
		if(spihwchunk(p, k) < 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

/*
 * Liga o modulo e faz o autoteste: com CS alto (painel fora do barramento)
 * manda 9600 bytes e mede.  Nao prova o roteamento dos pinos -- isso o
 * primeiro refresh real confere pelo BUSY.
 */
static int
spihwsetup(void)
{
	uchar buf[SPIFIFO];
	ulong v, t;
	int i, n, chunks;

	v = SYSR(SYSPERICLKEN0) | SPI2CLKEN;
	SYSW(SYSPERICLKEN0, v);
	SYSW(SYSPERICLKEN1, SYSR(SYSPERICLKEN1) | SPI2DMACLKEN);
	SYSW(SYSPERICRSTEN0, SYSR(SYSPERICRSTEN0) | SPI2CLKEN);
	SYSW(SYSPERICRSTEN0, SYSR(SYSPERICRSTEN0) & ~(ulong)SPI2CLKEN);

	/* modulo ligado, fonte = PLL 80 MHz (SPI_CLK_GATE_REG) */
	SPIW(SPICLKGATE, (1<<2)|(1<<1)|1);

	/* modo 0, so' fase de dados no MOSI, MSB first, CS por GPIO */
	SPIW(SPIUSER, SPIUSRMOSI);
	SPIW(SPIUSER1, 0);
	SPIW(SPIUSER2, 0);
	SPIW(SPICTRL, 0);
	SPIW(SPIMISC, 0);
	SPIW(SPICLOCK, SPICLKDIV);
	SPIW(SPIMSDLEN, 0);

	/* CLK/MOSI pelo GPIO matrix; CS (GPIO15) e DC (GPIO16) ficam GPIO */
	GPIOOUTSEL(PSCK) = FSPICLKOUT;
	GPIOOUTSEL(PMOSI) = FSPIDOUT;
	gpioconf(PSCK, 0, 0);
	gpioout(PSCK, 0);
	gpioconf(PMOSI, 0, 0);
	gpioout(PMOSI, 0);

	memset(buf, 0xa5, sizeof buf);
	if(spihwwrite(buf, 1) < 0)
		return -1;
	chunks = 150;			/* 9600 B = 10% de um frame */
	t = nowus();
	for(n = 0; n < chunks; n++){
		if(spihwwrite(buf, SPIFIFO) < 0)
			return -1;
		if(spius && usince(t) > 300000)
			return -1;	/* < 0,3 MB/s: nao compensa */
	}
	spitestus = spius ? usince(t) : 0;
	if(spitestus){
		/* 96000 B em quanto? (estimativa linear) */
		spitestus *= 10;
		/* 96000 B = 768000 bits: MHz*10 = 7680000/us */
		/* 96000 B = 768000 bits: MHz*10 = 7680000/us */
		print("epd: spi2 ok: 9600 B em %ludus -> frame de 96000 B em ~%ludus "
			"(~%lud.%lud MHz)\n", spitestus/10, spitestus,
			(7680000UL/spitestus)/10, (7680000UL/spitestus)%10);
	}
	(void)i;
	return 0;
}

/* volta CLK/MOSI para GPIO simples (bit-bang) */
static void
spipins(int hw)
{
	if(hw){
		GPIOOUTSEL(PSCK) = FSPICLKOUT;
		GPIOOUTSEL(PMOSI) = FSPIDOUT;
	}else{
		GPIOOUTSEL(PSCK) = SIGGPIOOUT;
		GPIOOUTSEL(PMOSI) = SIGGPIOOUT;
		gpioout(PSCK, 0);
		gpioout(PMOSI, 0);
	}
}

static void
spifail(char *why)
{
	if(spihw)
		print("epd: SPI2 failed (%s) after %lud B; back to bit-bang\n",
			why, spibytes);
	spihw = 0;
	spifallback = 1;
	spierr = 1;
	spipins(0);
}

static void
spiprobe(void)
{
	if(spihwsetup() < 0){
		print("epd: SPI2 did not finish a transfer; staying on bit-bang\n");
		spipins(0);
		spihw = 0;
		return;
	}
#if EPDSPI
	spihw = 1;
	print("epd: SPI2 on for refreshes (10 MHz, CPU FIFO, no DMA)\n");
#else
	spihw = 0;
	spipins(0);
	print("epd: SPI2 only in the self-test; refreshes on bit-bang (EPDSPI=0)\n");
#endif
}

static int
busy(void)
{
	return (*(volatile ulong*)(GPIOBASE+GIN) & (1UL<<PBUSY)) != 0;
}

static int spihwwrite(uchar*, int);

/* SPI modo 0: MOSI muda com SCK baixo, o painel amostra na subida. */
static void
spibyte(int b)
{
	uchar c;
	int i;

	if(spihw){
		c = b;
		if(spihwwrite(&c, 1) < 0)
			spierr = 1;
		return;
	}
	for(i = 7; i >= 0; i--){
		if(b & (1<<i))
			MOSI_HI();
		else
			MOSI_LO();
		SCK_HI();
		SCK_LO();
	}
}

static void
spiwrite(uchar *p, int n)
{
	if(spihw){
		if(spihwwrite(p, n) < 0)
			spierr = 1;
		return;
	}
	while(n-- > 0)
		spibyte(*p++);
}

static void
cmd(int c)
{
	CS_LO();
	DC_LO();
	spibyte(c);
	DC_HI();
	CS_HI();
}

static void
cmddata(int c, uchar *d, int n)
{
	CS_LO();
	DC_LO();
	spibyte(c);
	DC_HI();
	spiwrite(d, n);
	CS_HI();
}

static void
cmd1(int c, int v)
{
	uchar b;

	b = v;
	cmddata(c, &b, 1);
}

/*
 * Espera o BUSY baixar (SSD1677: 1 = ocupado).  O loop usa delay(1), que
 * neste port e' um laco ocupado: sem interrupcao de timer nao ha sleep.
 * Devolve -1 no timeout -- o chamador desliga o painel e segue.
 *
 * lwus/lwwakes guardam quanto tempo real a espera custou; e' o numero que
 * separa "waveform do painel" de "laco de espera" no log do round 63.
 */
static int
waitidle(int ms, char *what)
{
	int i;
	ulong t;

	t = nowus();
	lwwakes = 0;
	lwname = what;
	for(i = 0; i < ms; i++){
		lwwakes++;
		if(!busy()){
			lwus = usince(t);
			return 0;
		}
		delay(1);
	}
	lwus = usince(t);
	print("epd: BUSY timeout (%s, %d ms); panel off\n", what, ms);
	return -1;
}

/*
 * Igual ao waitidle, mas amostra o BUSY em laco apertado com o SYSTIMER:
 * sem o passo de delay(1) (~5 ms no silicio) a duracao do waveform sai
 * com resolucao de microssegundos.  E' o que mede o custo do vidro.
 */
static int
waitidleus(ulong usmax, char *what)
{
	ulong t, ty;

	t = ty = nowus();
	lwwakes = 0;
	lwname = what;
	while(busy()){
		lwwakes++;
		if(epdabort){
			lwus = usince(t);
			print("epd: refresh aborted while waiting for BUSY (%s)\n", what);
			return -1;
		}
		if(epdclockok && usince(t) > (int)usmax){
			lwus = usince(t);
			print("epd: BUSY timeout (%s, %lud us)\n",
				what, usmax);
			return -1;
		}
		if(lwwakes > 5000000UL){	/* ~15 s mesmo com o relogio morto */
			lwus = usince(t);
			print("epd: BUSY timeout (%s, no clock)\n",
				what);
			return -1;
		}
		/*
		 * O waveform leva ~1-2 s.  Antes o kproc ficava girando nesse
		 * laco e o sistema inteiro parava (escalonamento cooperativo):
		 * o toque nao era lido e o `raise` do cliente so' era
		 * processado depois do refresh.  Ceder a CPU a cada ~2 ms
		 * deixa o wm desenhar e o touch amostrar; o refresh seguinte
		 * ja' pega o desenho novo.  Sem SYSTIMER (QEMU, relogio que
		 * parou) o tempo nao pode ser medido: cede a cada ~2048
		 * voltas, que e' a mesma ordem de grandeza.
		 */
		if(epdclockok && up != nil){
			/*
			 * With the clock tick running, sleep for real: the
			 * busy 2 ms slices of this loop were CPU taken from
			 * the Dis VM during every waveform (~0.5-1.2 s).
			 */
			tsleep(&up->sleep, return0, nil, 10);
			ty = nowus();
		}else if(epdclockok){
			if(usince(ty) >= 2000){
				sched();
				ty = nowus();
			}
		}else if((lwwakes & 0x7ff) == 0){
			sched();
		}
	}
	lwus = usince(t);
	return 0;
}

static void
reset(void)
{
	ulong t;

	t = nowus();
	RST_LO();
	epdms(EPDFAST ? 5 : 10);	/* datasheet/vendor: RST baixo 10 ms */
	RST_HI();
	epdms(EPDFAST ? 5 : 10);
	resetus = usince(t);
}

/*
 * Le o byte de REV (0x70) pelo SDA (o proprio MOSI, solto como entrada).
 * E' o probe que distingue SSD1677 de SSD2677 sem datasheet na mao: o
 * SSD2677 responde 0x07; no SSD1677 ninguem dirige a linha (0x00/0xFF,
 * dependendo do pull) e a decisao cai no nivel ocioso do BUSY.
 */
static int
readrev(void)
{
	int i, v, b;

	reset();
	CS_LO();
	DC_LO();
	spibyte(CREV);
	DC_HI();
	gpioconf(PMOSI, 1, 1);		/* SDA = entrada com pull-up */
	delay(1);			/* tempo do painel dirigir o 1o bit */
	v = 0;
	for(i = 0; i < 8; i++){
		b = (*(volatile ulong*)(GPIOBASE+GIN) >> PMOSI) & 1;
		v = (v<<1) | b;
		SCK_HI();
		SCK_LO();
	}
	CS_HI();
	gpioconf(PMOSI, 0, 0);		/* volta a saida, nivel 0 */
	return v;
}

/*
 * Nivel em que o BUSY estabiliza depois de um reset: 0 no SSD1677,
 * 1 no SSD2677 (que fica com o pino em alta).  Espera a primeira
 * mudanca ou 200 ms, como ready_level() do driver MicroPython.
 */
static int
busyidle(void)
{
	int i, lvl, n;

	reset();
	lvl = busy();
	/*
	 * The vendor driver samples for 200 ms looking for the first BUSY
	 * change.  With 200 samples of delay(2) that window was 400 delay()
	 * units -- 400 ms at 1 ms/unit, 1.5 s on a unit with the old 3.75 ms
	 * loop -- and it dominated the boot.  The level after a reset is
	 * stable in microseconds; the window only guards against a panel
	 * that drives BUSY later, so 20 samples of delay(1) are plenty
	 * (EPDFAST keeps 10).  That is 20 units instead of 400.
	 */
	n = EPDFAST ? 10 : 20;
	for(i = 0; i < n; i++){
		delay(1);
		if(busy() != lvl)
			return !lvl;
	}
	return lvl;
}

/*
 * Sequencia de init do vidro do Sticky (panel_log.py:INIT + _GLASS).
 * O border 0x80 e' o do init; o refresh grey usa 0x00 (em epdrefresh).
 */
static int
softinit(int fills)
{
	static uchar booster[] = { 0xae, 0xc7, 0xc3, 0xc0, 0x80 };
	static uchar driverout[] = { 0xdf, 0x01, 0x02 };	/* 479 gates + scan */
	static uchar xwin[] = { 0x00, 0x00, 0x1f, 0x03 };	/* 0..799 */
	static uchar ywin[] = { 0xdf, 0x01, 0x00, 0x00 };	/* 479..0 */
	static uchar homex[] = { 0x00, 0x00 };
	static uchar homey[] = { 0xdf, 0x01 };
	ulong tmo;

	/*
	 * Com o SPI2 ligado mas ainda nao provado (roteamento dos pinos), um
	 * BUSY que nao responde custaria 3 s por espera aqui -- e sao tres.
	 * 300 ms bastam de sobra para o SW reset e os fills (medidos no
	 * silicio: 6 us e 10-16 ms); se estourar, o chamador troca para
	 * bit-bang e repete o refresh.
	 */
	tmo = (spihw && !spiprovoked) ? 300000UL : INITWAIT*1000UL;
	filloldus = fillnewus = 0;
	lutok = 0;
	reset();
	cmd(0x12);			/* SW reset */
	epdms(10);			/* o pos-SW reset precisa de ~10 ms */
	if(waitidleus(tmo, "swreset") < 0)
		return -1;
	swus = lwus;
	cmd1(0x18, 0x80);		/* temp sensor interno */
	cmddata(0x0c, booster, sizeof booster);
	cmddata(0x01, driverout, sizeof driverout);
	cmd1(0x3c, 0x80);		/* border */
	cmd1(0x11, 0x01);		/* data entry: X sobe, Y desce */
	cmddata(0x44, xwin, sizeof xwin);
	cmddata(0x45, ywin, sizeof ywin);
	cmddata(0x4e, homex, sizeof homex);
	cmddata(0x4f, homey, sizeof homey);
	/*
	 * Os dois FILL enchem as RAM planes com 0xF7 e esperam BUSY cada um.
	 * Como cada refresh reescreve os 48000 B das duas planes do zero, o
	 * fill e' redundante depois do primeiro -- e' o que EPDSKIPFILL faz.
	 * O primeiro refresh mantem a sequencia do fornecedor (validada no
	 * silicio) para o painel sair do estado indefinido do boot.
	 */
	if(fills){
		cmd1(0x46, 0xf7);		/* FILL_OLD */
		if(waitidleus(tmo, "fill-old") < 0)
			return -1;
		filloldus = lwus;
		cmd1(0x47, 0xf7);		/* FILL_NEW */
		if(waitidleus(tmo, "fill-new") < 0)
			return -1;
		fillnewus = lwus;
	}
	return 0;
}

static ulong
fnv(ulong h, uchar *p, int n)
{
	while(n-- > 0)
		h = (h ^ *p++) * 16777619UL;
	return h;
}

/*
 * Pack one row of the framebuffer into levels, four pixels per load: the
 * framebuffer is in PSRAM.  The CPU is little-endian, the first pixel is
 * the low byte of the word; the product brings the four levels together in
 * its top byte, the first one highest, and no two terms overlap.
 */
static void
packrow(ulong *lev, uchar *fb, int w)
{
	ulong *p, *e, v;
	int i;

	p = (ulong*)fb;
	for(e = lev + LEVWORDS(w); lev < e; lev++){
		v = 0;
		for(i = 0; i < 4; i++)
			v = v>>8 | (*p++>>6 & 0x03030303UL)*0x40100401UL & 0xff000000UL;
		*lev = v;
	}
}

/*
 * Row `sy' of the frame being sent.  It comes from the snapshot; without
 * memory for one, from the live framebuffer, a row at a time.
 */
static ulong*
framerow(uchar *fb, int w, int sy)
{
	static ulong lev[LEVWORDS(PANELW)];

	if(snapfb != nil)
		return snapfb + sy*LEVWORDS(w);
	packrow(lev, fb + sy*w, w);
	return lev;
}

/*
 * Hash of what the panel SHOWS, for the refreshes with no shadow to
 * compare with.  The wm sometimes draws the same screen again with other
 * grey bytes of the same level: that is not a new image.
 */
static ulong
framehash(uchar *fb, int w, int h)
{
	ulong hash;
	int y;

	hash = 2166136261UL;
	for(y = 0; y < h; y++)
		hash = fnv(hash, (uchar*)framerow(fb, w, y), LEVWORDS(w)*4);
	return hash;
}

/*
 * O attachscreen marca o framebuffer com 0xAA.  O wm faz um drawflush
 * antes de desenhar o About; sem esta checagem o painel gastaria um
 * refresh grey (~1,2 s) para mostrar so' a marca cinza.  O hash do
 * framebuffer tambem evita repetir um refresh identico ao anterior
 * (o wm chama drawflush depois de desenhar e outra vez no idle).
 */
static int
allaa(uchar *p, int n)
{
	while(n-- > 0)
		if(*p++ != 0xAA)
			return 0;
	return 1;
}

/*
 * Words of levels: 16 pixels, two bits each.  A mask has both bits of a
 * pixel set or clear.
 */
#define	LOBITS	0x55555555UL

/* one bit per pixel, in the low bit of the pair -> mask */
static ulong
pairs(ulong v)
{
	v &= LOBITS;
	return v | v<<1;
}

/* how many pixels: one bit per pixel, in the low bit of the pair */
static int
npix(ulong v)
{
	v &= LOBITS;
	v = (v & 0x33333333UL) + (v>>2 & 0x33333333UL);
	v = v + (v>>4) & 0x0f0f0f0fUL;
	v *= 0x01010101UL;
	return v >> 24;
}

/*
 * One bit of each pair, for 8 pixels to a byte: the left one of the even
 * pixels and the right one of the odd.  At scale 1 those are the panel
 * pixel's own columns in the pair that ditpair() makes; in a mask the two
 * are the same.
 */
static void
squeeze(ulong v, uchar *p)
{
	v = v>>4 & 0x08080808UL | v>>2 & 0x06060606UL | v & 0x01010101UL;
	p[0] = v<<4 & 0xf0 | v>>8 & 0x0f;
	p[1] = v>>12 & 0xf0 | v>>24 & 0x0f;
}

/* and back: 16 pixels of the dither map -> mask */
static ulong
spread(uchar *p)
{
	ulong v;

	if((p[0] | p[1]) == 0)
		return 0;
	v = p[0]>>4 | (p[0]&15)<<8 | (ulong)(p[1]>>4)<<16 | (ulong)(p[1]&15)<<24;
	v = (v & 0x08080808UL)<<3 | (v & 0x04040404UL)<<2 |
		(v & 0x02020202UL)<<1 | v & 0x01010101UL;
	return pairs(v);
}

/*
 * "dither on": grey goes out dithered in the fast partial (the default
 * with EPDDITHER=1).  "dither off": a change to grey pays the grey full
 * again, true greys every time.  Turning it off asks for the grey clean
 * at the next quiet moment, so the dithered greys on the glass become
 * true greys.
 */
void
epdcleansoon(int grey)
{
	epdcleannext = grey ? 2 : 1;
}

void
epdsetdither(int on)
{
#if EPDPARTIAL
	if(epddither && !on)
		cleandue = 1;
#endif
	epddither = on != 0;
}

/*
 * EPDDITHER: the levels `v' as a mono partial draws them on panel row `y',
 * two panel pixels per pixel, 1 = white.  Dark grey is a checkerboard,
 * light grey one black pixel in each 2x2 cell.
 */
static ulong
ditpair(ulong v, int y)
{
	ulong hi, lo;

	hi = v>>1 & LOBITS;
	lo = v & LOBITS;
	if(y & 1)
		return (hi | lo)<<1 | hi;
	return (hi & lo)<<1 | hi | lo;
}

/*
 * The new or the old plane of a dithered mono partial.  The controller
 * drives a pixel by the transition old -> new, so the old bit has to be
 * what the glass really shows:
 *   unchanged, true grey on the glass: 0/0, as the plain mono partial;
 *   unchanged otherwise: the pixel's own bit in both planes;
 *   changed: new is the target bit; old is the glass bit when it is known
 *   (black, white or dithered), and the opposite of new over a true grey,
 *   so that pixel is always driven (the plain mono coding left a grey
 *   going to black untouched).
 * `d' is the mask of the pixels dithered on the glass.
 */
static ulong
dithplane(ulong s, ulong p, ulong d, int y, int plane)
{
	ulong t, x, tg, keep;

	t = ditpair(s, y);
	tg = pairs(p ^ p>>1) & ~d;		/* true grey on the glass */
	x = s ^ p;
	keep = tg & ~pairs(x | x>>1);		/* ... and it stays */
	if(plane)
		t = ~t & tg | ditpair(p, y) & ~tg;
	return t & ~keep;
}

/*
 * After a dithered partial: a pixel that changed now shows its target as
 * drawn by the partial (dithered if grey, exact if black or white).
 */
static void
dithupdate(ulong *s, ulong *p, uchar *dith, int w, int h)
{
	int y, j;
	ulong x, g;
	uchar ch[2], gr[2], *d;

	for(y = 0; y < h; y++){
		d = dith + y*DITBYTES(w);
		for(j = 0; j < LEVWORDS(w); j++, s++, p++, d += 2){
			x = *s ^ *p;
			if(x == 0)
				continue;
			x = pairs(x | x>>1);
			g = pairs(*s ^ *s>>1);
			squeeze(x, ch);
			squeeze(x & g, gr);
			d[0] = d[0] & ~ch[0] | gr[0];
			d[1] = d[1] & ~ch[1] | gr[1];
		}
	}
}

/*
 * Compare the frame with the one on the glass.  A change to black (level
 * 0) or white (level 3) fits a mono partial; grey at the *destination* of
 * a changed pixel needs the grey waveform or the dither (mono cannot write
 * grey); grey that does not change stays (the LUT does not drive that
 * pixel).
 *
 * Returns the number of pixels whose level changed; *ngrey counts the ones
 * that changed *to* grey, and [*y0, *y1) are the rows that changed.
 */
static int
framediff(int w, int h, int *ngrey, int *y0, int *y1)
{
	ulong *s, *p, x;
	int y, j, n, c, g;

	s = snapfb;
	p = prevfb;
	c = g = 0;
	*y0 = *y1 = 0;
	for(y = 0; y < h; y++){
		n = c;
		for(j = 0; j < LEVWORDS(w); j++, s++, p++){
			x = *s ^ *p;
			if(x == 0)
				continue;
			x |= x>>1;
			c += npix(x);
			g += npix(x & (*s ^ *s>>1));
		}
		if(c != n){
			if(n == 0)
				*y0 = y;
			*y1 = y + 1;
		}
	}
	*ngrey = g;
	return c;
}

/*
 * Wear of a mono partial, rows [y0, y1): every pixel whose level changes
 * is driven by the waveform once more.  Returns how many pixels became
 * worn (reached EPDWEARK) and sets `wearhot' when one reaches EPDWEARCAP.
 */
static int
wearadd(int w, int y0, int y1)
{
	ulong *s, *p, x;
	uchar *wear;
	int y, j, k, worn;

	worn = 0;
	s = snapfb + y0*LEVWORDS(w);
	p = prevfb + y0*LEVWORDS(w);
	for(y = y0; y < y1; y++)
		for(j = 0; j < LEVWORDS(w); j++){
			x = *s++ ^ *p++;
			if(x == 0)
				continue;
			x |= x>>1;
			wear = wearfb + y*w + j*16;
			for(k = 0; k < 16; k++, wear++){
				/* byte k/4 of the word, the left pixel on top */
				if((x>>(k ^ 3)*2 & 1) == 0 || *wear == 255)
					continue;
				++*wear;
				if(*wear == EPDWEARK)
					worn++;
				if(*wear == EPDWEARCAP)
					wearhot = 1;
			}
		}
	return worn;
}

/*
 * One row of a plane of the current refresh: panel row `y' of the frame.
 * Everything that sends a row goes through here, so that a plane written
 * again (the EPDWIN sync) is the plane written before.  Without memory for
 * dithfb nothing goes out dithered, so every grey on the glass is true.
 *
 * A full has the two bits of the level inverted: 0x24 is 1 in the levels
 * 0 and 1, 0x26 in the levels 0 and 2.
 */
static void
buildrow(uchar *fb, int w, int h, int y, int part, int plane, ulong *row, int *nlev)
{
	ulong *lev, *prev, s, v, hi;
	uchar *dith, *out;
	int j, sy, n1, n2, n3, big;

	sy = y*h/PANELH;
	lev = framerow(fb, w, sy);
	prev = part ? prevfb + sy*LEVWORDS(w) : nil;
	dith = part && dithfb != nil ? dithfb + sy*DITBYTES(w) : nil;
	big = w == PANELW/2;
	out = (uchar*)row;
	for(j = 0; j < LEVWORDS(w); j++){
		s = lev[j];
		if(part)
			v = dithplane(s, prev[j], dith != nil ? spread(dith + 2*j) : 0, y, plane);
		else
			v = pairs(plane ? ~s : ~s>>1);
		if(big)
			row[j] = v;		/* a pixel is a pair of the panel's */
		else
			squeeze(v, out + 2*j);
	}
	if(nlev != nil){
		n1 = n2 = n3 = 0;
		for(j = 0; j < LEVWORDS(w); j++){
			s = lev[j];
			hi = s>>1;
			n1 += npix(s & ~hi);
			n2 += npix(hi & ~s);
			n3 += npix(hi & s);
		}
		big++;
		nlev[0] += (w - n1 - n2 - n3)*big;
		nlev[1] += n1*big;
		nlev[2] += n2*big;
		nlev[3] += n3*big;
	}
}

/*
 * Envia o framebuffer atual e dispara um refresh de 4 tons.
 *
 * O SSD1677 precisa de reset antes de CADA waveform grey: numa unidade,
 * o segundo refresh grey sem reset trocou os dois cinzas do meio (nota
 * do driver MicroPython).  Por isso softinit() abre esta funcao.
 * O update 0xd7 ja' desliga a alta tensao no fim; nao ha power_off.
 */
/*
 * The vendor ends a mono partial with 0x22 = 0x03 (analog and clock off):
 * without it the glass stays polarised.  Called with the SPI bus held.
 * -1: not confirmed.
 */
static int
poweroff(void)
{
	ulong t;
	int r;

	cmd1(0x3c, 0x80);
	cmd1(0x22, 0x03);
	t = nowus();
	cmd(0x20);
	r = waitidleus(BUSYMAX*1000UL, "power-off");
	lastoffus = usince(t);
	return r < 0 || spierr ? -1 : 0;
}

/* the power-off a mono partial left for later (EPDWIN) */
static void
hvoff(void)
{
	lastoffus = 0;
	if(!hvon)
		return;
	hvon = 0;
	if(poweroff() < 0){
		epdfails++;
		panelunk = 1;
		print("epd: power-off not confirmed; the next refresh is a full\n");
	}
}

/*
 * Our partial waveform.  It takes the same planes as the panel's own: a
 * pixel is driven by old -> new (0x26 -> 0x24), 0 -> 1 to white and 1 -> 0
 * to black, and the rows of the table for 0 -> 0 and 1 -> 1 stay at zero,
 * which is VSS.  A refresh is Pulses activations of 8 frames driving and
 * one at rest, ~10 ms each (frame rate code 8).
 *
 * The voltages are the controller's power-on values: gates 20 V, sources
 * 15, 5 and -15 V (the panel's limit is 17); VCOM is ours, -1.5 V
 * (theirs is -1.2): it is what the still pixels feel, and at -1.2 V their
 * black weakened over 20 partials.  More negative darkens the white.
 *
 * The table, the pulses and the register values come from the SSD1677
 * driver of SolarOS, whose waveform is from Fastwave
 * (https://github.com/bootdsc/Fastwave-Eink-Driver), Copyright 2026
 * Bootdsc; both under the Apache License 2.0: see NOTICE.fastwave.
 * Changed here: written again for this driver, which sends the frame and
 * the one before it instead of a mask for each colour, and with another
 * VCOM.
 */
enum {
	Pulses	= 5,
};

static int
loadlut(void)
{
	static uchar volts[] = { 0x41, 0xa8, 0x32 };
	static uchar zero[10];
	uchar lut[105];

	lutok = 0;
	cmd1(0x22, 0x80);		/* the clock on */
	cmd(0x20);
	epdms(1);
	if(waitidleus(BUSYMAX*1000UL, "clock on") < 0)
		return -1;
	memset(lut, 0, sizeof lut);
	lut[10] = 0x80;			/* 0 -> 1: VSL in the first phase */
	lut[20] = 0x40;			/* 1 -> 0: VSH1 */
	lut[50] = 8;			/* frames of the first phase */
	lut[51] = 1;			/* and of the second, at VSS */
	memset(lut+100, 0x88, 5);	/* frame rate */
	cmddata(0x32, lut, sizeof lut);
	cmd1(0x03, 0x17);
	cmddata(0x04, volts, sizeof volts);
	cmd1(0x2c, 0x3c);	/* VCOM -1.5 V */
	cmddata(0x37, zero, sizeof zero);
	if(spierr)
		return -1;
	lutok = 1;
	return 0;
}

static int
hasgrey(uchar *fb, int w, int h)
{
	ulong *lev;
	int y, j;

	for(y = 0; y < h; y++){
		lev = framerow(fb, w, y);
		for(j = 0; j < LEVWORDS(w); j++)
			if(((lev[j] ^ lev[j]>>1) & LOBITS) != 0)
				return 1;
	}
	return 0;
}

/* one panel row in black and white, greys as the dither pattern */
static void
bwrow(uchar *fb, int w, int h, int y, ulong *row)
{
	ulong *lev, v;
	int j;

	lev = framerow(fb, w, y*h/PANELH);
	for(j = 0; j < LEVWORDS(w); j++){
		v = ditpair(lev[j], y);
		if(w == PANELW)
			squeeze(v, (uchar*)row + 2*j);
		else
			row[j] = v;
	}
}

/*
 * The inverse pre-pass (epdinvclean): 0x24 = the inverse of the final
 * panel bit, 0x26 = the final bit, so the fast LUT drives every pixel to
 * its opposite; then power off.  Called right after a softinit; the grey
 * full that follows does its own softinit.  With epdfullmono the pass is
 * the black and white full of the final image instead, which clears the
 * glass for the grey one.
 */
static int
invpass(uchar *fb, int w, int h)
{
	static uchar homex[] = { 0x00, 0x00 };
	static uchar homey[] = { 0xdf, 0x01 };
	ulong row[ROWBYTES/4];
	int pass, y, j;

	/* border: HiZ as in the mono partial, or the vendor's for its full */
	cmd1(0x3c, epdfullmono ? 0x01 : 0xc0);
	for(pass = 0; pass < 2; pass++){
		cmddata(0x4e, homex, sizeof homex);
		cmddata(0x4f, homey, sizeof homey);
		CS_LO();
		DC_LO();
		spibyte(pass == 0 ? 0x24 : 0x26);
		DC_HI();
		for(y = 0; y < PANELH; y++){
			if(epdabort)
				break;
			bwrow(fb, w, h, y, row);
			if(pass == 0 && !epdfullmono)
				for(j = 0; j < nelem(row); j++)
					row[j] = ~row[j];	/* new: the opposite */
			spiwrite((uchar*)row, ROWBYTES);
		}
		CS_HI();
	}
	if(spierr || epdabort)
		return -1;
	cmd1(0x21, epdfullmono == 2 ? 0x40 : 0x00);
	cmd1(0x22, epdfullmono ? 0xf7 : 0xfc);
	cmd(0x20);
	if(waitidleus((epdfullmono ? MONOMAX : BUSYMAX)*1000UL, "pre-pass") < 0)
		return -1;
	if(!epdfullmono && poweroff() < 0)	/* 0xF7 powers off by itself */
		return -1;
	epdinvpasses++;
	return 0;
}

/*
 * The sleep screen's clean (/dev/epdctl "clean", which wm/power writes
 * before it) and the first refresh of the boot start with the inverse
 * pre-pass.  A failed pass
 * only costs the pre-pass: the grey full still runs after its softinit.
 */
static void
invclean(int mono, int fills, uchar *fb, int w, int h)
{
	if(mono || !epdinvclean || !invthis)
		return;
	invthis = 0;
	if(softinit(fills) < 0)
		return;
	if(invpass(fb, w, h) < 0)
		print("epd: pre-pass failed; grey clean only\n");
}

/*
 * The refresh did not complete.  The panel stays unknown (panelunk), a
 * "clean" it had taken goes back to the queue, and SPI2, if it was in use,
 * gives way to the bit-bang: refresh() tries once more.
 */
static int
failed(char *why, int asked)
{
	epdfails++;
	epdinrefresh = 0;
	if(asked)
		epdcleannext = asked;
	print("epd: refresh#%d failed (%s)\n", epdn + 1, why);
	if(spihw)
		spifail(why);
	return Rfail;
}

static int
dorefresh(void)
{
	static uchar homex[] = { 0x00, 0x00 };
	static uchar homey[] = { 0xdf, 0x01 };
	static uchar tempset[] = { 0x67, 0x00 };	/* waveform grey do OTP */
	int w, h, pass, y, nlev[4];
	int countlev, part, nchg, ngrey, rose, asked, same, ndiff, diffgrey;
	char *why;
	uchar *fb;
	ulong *t, row[ROWBYTES/4];
	ulong hi, lo, hash, fbhash;
	ulong t0, t1, thash, tinit, tp[2], tb[2], ts[2], tupd, twave, tend;
	ulong dfirst, dlast, drawus, waitus, gmax;
	int g150, g400;
	int gen, dcount, dinref, dr[4], n, riseus, fills, bw;
	int win, pulse, npulse, keep, py0, py1, fy0, fy1;
	ulong tprep, tsync;
	ulong updus;
	uchar ywin[4], yhome[2];

	t0 = nowus();
	epdinrefresh = 1;
	spierr = 0;
	phase(PH_HASH);
	gen = epdgen;
	dcount = ndirty;
	dinref = ndirtyinref;
	dfirst = tfirstdirty;
	dlast = tlastdirty;
	gmax = maxgapus;
	g150 = ngap150;
	g400 = ngap400;
	maxgapus = 0;
	ngap150 = 0;
	ngap400 = 0;
	drawus = (dcount && dfirst && dlast) ? (ulong)(int)(dlast - dfirst) : 0;
	waitus = (dcount && dlast) ? (ulong)(int)(t0 - dlast) : 0;
	dr[0] = dirtyr[0];
	dr[1] = dirtyr[1];
	dr[2] = dirtyr[2];
	dr[3] = dirtyr[3];
	ndirty = 0;
	ndirtyinref = 0;
	dirtyr[0] = dirtyr[1] = dirtyr[2] = dirtyr[3] = 0;

	fb = screenfb(&w, &h);
	if(fb == nil || w <= 0 || h <= 0){
		if(epdskipnofb++ < 3)
			print("epd: no framebuffer (Draw was never opened)\n");
		epdinrefresh = 0;
		return Rskip;
	}
	if(epdn == 0 && allaa(fb, w*h)){
		if(epdskipaa++ < 3)
			print("epd: framebuffer is still the 0xAA mark (nothing drawn); refresh postponed\n");
		epdinrefresh = 0;
		return Rskip;
	}
	t1 = nowus();
#if EPDPARTIAL
	/*
	 * Freeze the frame this refresh sends, in levels.  The wm can draw
	 * during the refresh (the epd does not block it): the frame compared,
	 * counted and sent has to be the one that becomes the shadow.  Only
	 * without memory for the copy is the live framebuffer read again.
	 */
	if(prevfb == nil)
		prevfb = malloc(h*LEVWORDS(w)*4);
	if(snapfb == nil)
		snapfb = malloc(h*LEVWORDS(w)*4);
	if(snapfb != nil)
		for(y = 0; y < h; y++)
			packrow(snapfb + y*LEVWORDS(w), fb + y*w, w);
#endif
	fbhash = 0;
	ndiff = diffgrey = fy0 = fy1 = 0;
	if(prevok){			/* the two buffers are there */
		ndiff = framediff(w, h, &diffgrey, &fy0, &fy1);
		same = ndiff == 0;
	}else{
		fbhash = framehash(fb, w, h);
		same = fbhash == lastfbfnv;
	}
	thash = usince(t1);
#if !EPDNOSKIP
	if(hadfb && same && !epdforceclean && !panelunk){
		epdskiphash++;
#ifndef FAULTTEST	/* the tests in QEMU wait for the line (scripts/clocktest-qemu.py) */
		if(epdskiphash <= 3 || epdskiphash % 100 == 0)
#endif
			print("epd: framebuffer same as the last refresh; nothing to send (skip=%lud gen=%d dirty=%d)\n",
				epdskiphash, gen, dcount);
		epdinrefresh = 0;
		return Rskip;
	}
#endif
	fills = 1;
#if EPDSKIPFILL
	if(epdn > 0 && !panelunk)
		fills = 0;
#endif
	/*
	 * Partial mono (EPDPARTIAL): so' quando o frame anterior e' conhecido
	 * e TODO pixel que mudou vai para preto (0) ou branco (3).  Cinza no
	 * destino de um pixel que muda exige o waveform grey (1,22 s); cinza
	 * que nao muda fica no vidro porque o LUT mono nao aciona o pixel
	 * (velho == novo).  No partial so' a area que muda e' acionada -- a
	 * tela nao pisca inteira.  Ver docs/ux-design.md §2.4.
	 */
	part = 0;
	nchg = 0;
	ngrey = 0;
	why = epdn == 0 ? "boot" : panelunk ? "recover" : "full";
#if EPDPARTIAL
	if(dithfb == nil && (dithfb = malloc(h*DITBYTES(w))) != nil)
		memset(dithfb, 0, h*DITBYTES(w));
	if(hadfb && prevok && !panelunk){
		nchg = ndiff;
		ngrey = diffgrey;
		part = ngrey == 0;
		if(epddither && dithfb != nil)
			part = 1;	/* grey goes out dithered */
		/*
		 * nchg == 0 gets here only for a clean, or with EPDNOSKIP=1,
		 * which forces the refresh as its name promises.
		 */
		if(nchg == 0 && !epdforceclean){
			part = 0;
			why = "noskip";
		}else{
			if(part)
				why = ngrey ? "dith" : "mono";
			else
				why = "grey";
			if(part && nchg > (w*h/100)*EPDAREAPCT){
				part = 0;	/* mudanca grande */
				why = "area";
			}
		}
		/*
		 * A regra de area (recusar o parcial quando o retangulo sujo
		 * passava de 90% da tela) SAIU -- sessao de performance, §77.
		 * Numa troca de ficha de texto o diff cobria o palco quase
		 * inteiro, entao TODA troca virava grey full de 1,42 s.  O
		 * `framediff' acima ja' garante que todo pixel que MUDA vai para
		 * L0/L3, e o parcial mono so' aciona o pixel que muda.
		 *
		 * The grey clean is earned by wear, not by the number of
		 * partials (see EPDWEARK above): only the pixels this partial
		 * drives add to it.
		 */
		if(part && wearfb == nil && (wearfb = malloc(w*h)) != nil)
			memset(wearfb, 0, w*h);
		if(part && wearfb != nil){
			nworn += wearadd(w, fy0, fy1);
			if(nchg >= EPDFADEPX)
				npartfade++;
			npartall++;
			if(!cleandue && (npartfade >= EPDPARTMAX ||
			    epdpartall != 0 && npartall >= epdpartall ||
			    nworn >= (w*h/1000)*EPDWEARPM || wearhot)){
				cleandue = 1;
				npartdue = 0;
			}
		}
		if(part && cleandue){
			if(!epdforceclean && npartdue < EPDPARTCAP &&
			    nchg < (w*h/100)*EPDCLEANPCT){
				/* due, but not now: the kproc cleans when the
				 * screen goes quiet (epdcleanms) */
				npartdue++;
			}else{
#if BATGUARD
				if(batlow()){
					/*
					 * Keep the partial and defer the grey
					 * cleaning, which stays due.  With no
					 * pixel to change there is no partial
					 * either.
					 */
					if(nchg == 0){
						epdinrefresh = 0;
						phase(PH_IDLE);
						return Rskip;
					}
					if(batlowrun < 3 || (batlowrun % 16) == 0)
						print("power: low battery (%d%%) -> partial (cleaning postponed)\n",
							bqpct);
					batlowrun++;
					goto nolowclean;
				}
#endif
				print("epd: cleaning the glass (%d partials, %d real, %d worn px%s, nchg=%d)\n",
					npartrun, npartfade, nworn, wearhot ? ", hot spot" : "", nchg);
				why = "clean";
				part = 0;
			}
nolowclean:
			;
		}
		if(part && epdcleannext){
			part = 0;
			why = "clean";
		}
		if(part && glassgrey && epdfullmono && epddither){
			part = 0;	/* a partial cannot start from greys */
			why = "greys";
		}
#if BATGUARD
		if(!part && batlow()){
			if(batlowfull < 3 || (batlowfull % 32) == 0)
				print("power: low battery (%d%%) -> full refresh unavoidable (grey)\n",
					bqpct);
			batlowfull++;
		}
#endif
	}else if(prevfb == nil || snapfb == nil)
		why = "noshadow";
#endif
	/* the "clean" of /dev/epdctl: this refresh takes it (failed() gives
	 * it back), with the inverse pre-pass, as the first one of the boot */
	asked = epdcleannext;
	epdcleannext = 0;
	invthis = asked && hadfb || epdn == 0 && !batlow();
	/*
	 * The black and white full.  A grey image is only for the sleep
	 * screen, or with dither off.
	 */
	bw = 0;
#if EPDPARTIAL
	if(!part && epdfullmono && epddither && dithfb != nil)
		bw = asked != 2 || !hasgrey(fb, w, h);
#endif
	/*
	 * Changed rows of the framebuffer (mono partial only): the window
	 * the controller has to see.  Grey levels never matter here: a mono
	 * partial only changes pixels to L0/L3.
	 */
	win = 0;
	py0 = 0;
	py1 = PANELH;
#if EPDPARTIAL && EPDWIN
	if(part){
		if(fy1 > fy0){
			py0 = fy0*PANELH/h;
			py1 = fy1*PANELH/h;
			win = ramsync && epdwarm && w*2 == PANELW;
		}
	}
#endif
	/*
	 * Our waveform is still in the controller since the last partial: no
	 * reset, both planes are sent whole again.
	 */
	pulse = part && !EPDWIN && epdpulse;
	keep = pulse && lutok && epdwarm;
	/*
	 * Marca de inicio (round 77): a linha de fim (`epd: r#...') so'
	 * aparece quando o refresh termina.  Se o painel travar no meio, o
	 * log antigo nao dizia NADA -- so' o ref=0 do beat.  Nas primeiras
	 * imagens (e de 32 em 32) o inicio sai antes do primeiro I/O.
	 */
	epdrefstart++;
	if(epdn < 3 || (epdn % 32) == 0)
		print("epd: r#%d start gen=%d dirty=%d+%d part=%d nchg=%d grey=%d why=%s [%d %d %d %d] flush=%lud\n",
			epdn + 1, gen, dcount, dinref, part, nchg, ngrey, why,
			dr[0], dr[1], dr[2], dr[3], epdflushcalls);
	tprep = usince(t0);
	tsync = 0;
	/* until this refresh ends cleanly nothing is known about the panel */
	panelunk = 1;
	epdwarm = 0;
	ramsync = 0;
	phase(PH_INIT);
	t1 = nowus();
	if(win || keep){
		resetus = swus = filloldus = fillnewus = 0;
	}else if(hvoff(), invclean(part || bw, fills, fb, w, h), softinit(fills) < 0)
		return failed("softinit without BUSY", asked);
	if(pulse && !keep && loadlut() < 0)
		return failed("waveform not loaded", asked);
	tinit = usince(t1);
	/* border: HiZ in the partial, 0 in the grey, the vendor's 0x01 in the mono full */
	cmd1(0x3c, pulse ? 0x80 : part ? 0xc0 : bw ? 0x01 : 0x00);
	memset(nlev, 0, sizeof nlev);
	/*
	 * O histograma de niveis custa ~31 ms por refresh (192.000
	 * incrementos) e so' serve de diagnostico: fica nas primeiras
	 * imagens e depois a cada 16 refreshes.
	 */
	countlev = epdn < 2 || (epdn % 16) == 0;
	hi = lo = 0;
	phase(PH_PLANES);
	if(!win){
		py0 = 0;
		py1 = PANELH;
	}else{
		/* Y goes down from gate 479: frame row y is gate 479-y */
		ywin[0] = (PANELH-1-py0) & 0xff;
		ywin[1] = (PANELH-1-py0) >> 8;
		ywin[2] = (PANELH-1-(py1-1)) & 0xff;
		ywin[3] = (PANELH-1-(py1-1)) >> 8;
		yhome[0] = ywin[0];
		yhome[1] = ywin[1];
		cmddata(0x45, ywin, sizeof ywin);
		epdwinrefs++;
		epdwinrows += py1 - py0;
	}
	for(pass = 0; pass < 2; pass++){
		hash = 2166136261UL;
		cmddata(0x4e, homex, sizeof homex);
		if(win)
			cmddata(0x4f, yhome, sizeof yhome);
		else
			cmddata(0x4f, homey, sizeof homey);
		CS_LO();
		DC_LO();
		spibyte(pass == 0 ? 0x24 : 0x26);
		DC_HI();
		tb[pass] = 0;
		ts[pass] = 0;
		tp[pass] = nowus();
		for(y = py0; y < py1; y++){
			if(epdabort)
				break;
			t1 = nowus();
			if(bw)
				bwrow(fb, w, h, y, row);
			else
				buildrow(fb, w, h, y, part, pass, row,
					(pass == 0 && countlev) ? nlev : nil);
			tb[pass] += usince(t1);
			t1 = nowus();
			spiwrite((uchar*)row, ROWBYTES);
			hash = fnv(hash, (uchar*)row, ROWBYTES);
			ts[pass] += usince(t1);
		}
		tp[pass] = usince(tp[pass]);
		CS_HI();
		if(pass == 0)
			hi = hash;
		else
			lo = hash;
	}
	if(spierr || epdabort)		/* half a plane: do not activate */
		return failed("transfer", asked);
	phase(PH_UPDATE);
	cmd1(0x21, bw && epdfullmono == 2 ? 0x40 : 0x00);	/* UPDATE_1; 0x40: 0x26 taken as 0 */
	npulse = 0;
	twave = 0;
again:
	if(pulse)
		cmd1(0x22, npulse == 0 ? 0xcc : 0x0c);	/* power up; show */
	else if(part)
		cmd1(0x22, 0xfc);	/* UPDATE_2 mono/partial: LUT rapido */
	else if(bw)
		cmd1(0x22, 0xf7);	/* load the temperature, mono full, power off */
	else{
		cmddata(0x1a, tempset, sizeof tempset);	/* temperatura forcada */
		cmd1(0x22, 0xd7);	/* clock+analog, grey, desliga */
	}
	tupd = nowus();
	cmd(0x20);			/* ACTIVATE */
	/*
	 * O BUSY sobe quando o booster liga (o painel levou ate' ~20 ms
	 * noutros controladores).  Medir esse atraso separa "tempo de
	 * comando" de "tempo de waveform" no log.
	 */
	riseus = 0;
	for(n = 0; !(rose = busy()); n++){
		riseus = usince(tupd);
		if(riseus > (pulse ? 50000 : 20000) || n > 2000000){
			rose = busy();	/* the CPU may have been away meanwhile */
			break;
		}
	}
	updus = (ulong)(usince(tupd) - riseus);
	/*
	 * A live panel raises BUSY in < 20 ms after the 0x20.  If it did not,
	 * the commands did not reach it (SPI2 routed to the wrong pins, a
	 * dead or stuck controller): no waveform ran, on SPI2 or bit-bang.
	 */
	if(!rose || spierr)
		return failed("BUSY did not rise at 0x20", asked);
	phase(PH_WAVE);
	if(waitidleus((bw ? MONOMAX : BUSYMAX)*1000UL,
	    part ? "partial" : bw ? "mono full" : "grey refresh") < 0)
		return failed("waveform never ends", asked);
	twave += lwus;
	if(pulse && ++npulse < Pulses){
		phase(PH_UPDATE);
		goto again;
	}
	if(bw)
		print("epd: mono full, wave=%ludus\n", twave);
	if(spihw)
		spiprovoked = 1;
	/*
	 * O 0xFC deixa a alta tensao ligada (bits 1/0 = 0); o fornecedor
	 * desliga depois com 0x22 = 0x03.  Sem isso o vidro fica polarizado.
	 */
	lastoffus = 0;
	phase(PH_OFF);
	if(part && EPDWIN)
		hvon = 1;	/* powered off by the kproc when the screen goes quiet */
	else if(part && poweroff() < 0)
		return failed("power-off", asked);
#if EPDPARTIAL && EPDWIN
	/*
	 * Bring 0x26 in line with 0x24 over the rows this partial changed:
	 * afterwards both planes are equal everywhere and the next mono
	 * partial can send just its own rows.  Same bytes as pass 0
	 * (`hi' is its hash): anything else and the next partial sends all.
	 */
	if(part){
		tsync = nowus();
		hash = 2166136261UL;
		yhome[0] = (PANELH-1-py0) & 0xff;
		yhome[1] = (PANELH-1-py0) >> 8;
		cmddata(0x4e, homex, sizeof homex);
		cmddata(0x4f, yhome, sizeof yhome);
		CS_LO();
		DC_LO();
		spibyte(0x26);
		DC_HI();
		for(y = py0; y < py1; y++){
			if(epdabort)
				break;
			buildrow(fb, w, h, y, part, 0, row, nil);
			hash = fnv(hash, (uchar*)row, ROWBYTES);
			spiwrite((uchar*)row, ROWBYTES);
		}
		CS_HI();
		if(spierr || epdabort)
			return failed("plane sync", asked);
		ramsync = hash == hi;
		tsync = usince(tsync);
	}
#endif
	tend = usince(t0);
	epdn++;
	epdrefdone++;		/* o vidro esta' pintado: o lateinit pode acordar */
	if(epdn == 1){
		/* o "primeiro pixel no vidro" (perf.c): fecha a conta do boot e
		 * solta o log do kernel que estava adiado (klogconsole) */
		perfmark("ref1");
		klogconsole(1);
		perfdump();
	}
	beatrefresh();		/* instrumentacao (beat.c): refreshes */
	/*
	 * `coalesced=M' (round 83): quantos flushes a mais foram fundidos
	 * nesta imagem.  Um flush = um commit do cliente (a Mesa), e a
	 * politica de throttle dela manda no maximo um por janela -- este
	 * numero e' a prova no log do kernel de que a coalescencia
	 * aconteceu (M>0) e de que nao houve uma fila de refreshes.
	 * `dirty=D+I' continua sendo os flushes dentro e fora do refresh.
	 */
	print("epd: r#%d gen=%d dirty=%d+%d coalesced=%d [%d %d %d %d] draw=%ludus wait=%ludus quiet=%ludus it=%d gap=%ludus gmax=%ludus g150=%d g400=%d blast=%ludus qt=%d part=%d nchg=%d off=%ludus grey=%d why=%s win=%d rows=%d cap=%d pulse=%d\n",
		epdn, gen, dcount, dinref,
		(dcount + dinref) > 0 ? dcount + dinref - 1 : 0,
		dr[0], dr[1], dr[2], dr[3],
		drawus, waitus, quietus, quietit,
		lastrefend ? (ulong)usince(lastrefend) : 0UL, gmax, g150, g400,
		blastus, epdquiet, part, nchg, lastoffus, ngrey, why, win, py1-py0, quietcap, pulse);
	print("epd: r#%d hash=%ludus init=%ludus(rst=%ludus sw=%ludus f1=%ludus f2=%ludus) "
		"p0=%ludus(b=%ludus s=%ludus) p1=%ludus(b=%ludus s=%ludus) "
		"upd=%ludus rise=%d wave=%ludus sync=%ludus prep=%ludus total=%ludus lev=%d/%d/%d/%d\n",
		epdn, thash, tinit, resetus, swus, filloldus, fillnewus,
		tp[0], tb[0], ts[0], tp[1], tb[1], ts[1],
		updus, riseus, twave, tsync, tprep, tend,
		nlev[0], nlev[1], nlev[2], nlev[3]);
	print("epd: r#%d hi=%8.8ux lo=%8.8ux%s%s\n", epdn, hi, lo,
		fills ? "" : " (no fills)", spihw ? " spi=hw" : "");
	lastfbfnv = fbhash;
	hadfb = 1;
#if EPDPARTIAL
	if(prevfb != nil && snapfb != nil){
		if(dithfb != nil){
			if(part)
				dithupdate(snapfb, prevfb, dithfb, w, h);
			else if(bw)
				memset(dithfb, 0xff, h*DITBYTES(w));	/* every grey is a pattern */
			else
				memset(dithfb, 0, h*DITBYTES(w));	/* a grey full paints true greys */
		}
		/* the frame sent is the shadow; the next one goes over the old */
		t = prevfb;
		prevfb = snapfb;
		snapfb = t;
		prevok = 1;
	}
#endif
	if(part)
		npartrun++;
	else{
		/* the grey full cleaned the glass: the wear starts over */
		if(wearfb != nil)
			memset(wearfb, 0, w*h);
		nworn = 0;
		wearhot = 0;
		npartfade = 0;
		npartall = 0;
		npartdue = 0;
		npartrun = 0;
		cleandue = 0;
		if(strcmp(why, "clean") == 0)
			epdcleans++;
	}
	lastpart = part;
	lastnchg = nchg;
	if(!part)
		glassgrey = !bw;
	phase(PH_LOG);
	lastrefend = nowus();
	epdwarm = 1;
	panelunk = 0;
	epdinrefresh = 0;
	phase(PH_IDLE);
	return part ? Rpart : Rfull;
}

/*
 * Um refresh com uma segunda chance: se o SPI2 falhar (roteamento, modulo),
 * spifail() ja' devolveu CLK/MOSI ao GPIO; a segunda volta sai em bit-bang.
 */
/*
 * The SPI bus (SCK GPIO13, MOSI GPIO14) is shared with the microSD slot
 * (sd.c).  A refresh holds it from start to end; the SD takes it around
 * each block.  While the SD has it, CLK/MOSI go back to plain GPIO (the
 * SD bit-bangs, with MISO on GPIO12) and return to SPI2 afterwards.
 */
static QLock	spibus;

void
spibuslock(void)
{
	qlock(&spibus);
	if(spihw)
		spipins(0);
}

void
spibusunlock(void)
{
	if(spihw)
		spipins(1);
	qunlock(&spibus);
}

/*
 * Light sleep (sleep.c, through board.c): no refresh may be cut in the
 * middle.  Take the bus (a refresh in progress finishes first), power the
 * panel's high voltage down, and keep the bus until the wake.  The glass
 * keeps its image without power; a drawing that arrives meanwhile is
 * refreshed after the wake.
 */
static int	epdsleepheld;
void	epdsleepunlock(void);

/*
 * /dev/epdctl "blank 1": the next sleep leaves the glass white, and the wake
 * brings the screen back.  For a sleep screen there was no memory for
 * (wm/power): with the old screen on it the device looks hung.  It takes no
 * memory and touches no window.
 */
int	epdblank;
static int blanked;
static int wiping;		/* the waveform is one colour, not the frame */
static int solid(int);

void
epdsleeplock(void)
{
	if(!epdok)
		return;
	qlock(&spibus);
	epdsleepheld = 1;
	spierr = 0;
	if(waserror()){		/* killed while waiting for BUSY: no sleep */
		panelunk = 1;
		epdsleepunlock();
		nexterror();
	}
	faultstep(StepPaneloff);
	if(epdblank){
		epdblank = 0;
		blanked = 1;
		panelunk = 1;		/* the wake sends the whole screen */
		ramsync = 0;
		epdabort = 0;
		wiping = 1;
		if(solid(1) < 0)
			print("epd: the glass did not go blank for the sleep\n");
		wiping = 0;
		phase(PH_SLEEP);
	}
	hvoff();
	epdwarm = 0;		/* start from a reset after the sleep */
	poperror();
}

void
epdsleepunlock(void)
{
	if(!epdsleepheld)
		return;
	epdsleepheld = 0;
	qunlock(&spibus);
	if(blanked){
		blanked = 0;
		epdgen++;
		wakeup(&epdr);
	}
}

/* returns what reached the glass: see Rfail... */
static int
refresh(void)
{
	int i, r, gen;

	qlock(&spibus);
	if(waserror()){
		qunlock(&spibus);
		nexterror();
	}
	r = Rfail;
	gen = epdgen;
	for(i = 0; i < 2 && r == Rfail; i++){
		epdabort = 0;
		gen = epdgen;	/* what is drawn from here on may miss this image */
		r = dorefresh();
	}
	if(r != Rfail)
		epdshown = gen;
	epdabort = 0;
	poperror();
	qunlock(&spibus);
	if(r != Rfail){
		if(r != Rskip)
			epdnabort = 0;
		return r;
	}
	/*
	 * Both tries failed.  The kproc tries again when the screen goes
	 * quiet (panelunk); if that fails too the panel is given up, better
	 * than the system waiting on it for ever (wm, touch and shell go on).
	 * A reboot probes it again.
	 */
	if(++epdnabort >= 2){
		print("epd: panel off after %d failed refreshes in a row\n",
			epdnabort);
		epdok = 0;
	}
	phase(PH_IDLE);
	return r;
}

/*
 * Watchdog chamado pelo kproc "beat" (main.c): se um refresh esta' numa
 * fase ha' mais de 6 s, aborta e registra onde.  Devolve o nome da fase.
 */
char*
epdwatch(void)
{
	static ulong lastwarn, laststale;
	static int nwarn, nstale;
	ulong age;
	ulong since;
	int t;

	/*
	 * So' as fases DENTRO de um refresh interessam.  `sleep` (o kproc
	 * parado esperando flushmemscreen), `silence` (espera de silencio,
	 * que pode durar enquanto o cliente desenha) e `idle` podem ficar
	 * legitimamente paradas por minutos -- na primeira versao o `sleep`
	 * disparava "WATCHDOG ... ha 6003959 ms" a cada volta do laco do
	 * console (falso positivo, 19 linhas/s, e ainda inundava o Log do
	 * wm).  Ver docs/port-plan.md §61.11.
	 */
	if(epdphase <= PH_QUIET || epdphaseus == 0){
		/*
		 * Vigia de "flush sem refresh" (round 77): o kproc do painel
		 * e' o unico que executa dorefresh.  Se chegaram flushes e
		 * nenhum refresh comecou em 3 s, alguma coisa prendeu o kproc
		 * (ou ele nao existe).  Reacorda e grita uma vez a cada 5 s;
		 * o beat mostra `epdflush' crescendo e `ref' parado.
		 */
		since = tfirstdirty;	/* not the last: flushes may never stop */
		if(lastrefend && (int)(lastrefend - since) > 0)
			since = lastrefend;
		if(!epdinrefresh && ndirty > 0 && usince(since) > 3000000){
			if(!laststale || usince(laststale) > 5000000){
				laststale = nowus();
				print("epd: %d flush(es) for %d ms without a refresh; waking the kproc again (%d) phase=%s gen=%d last=%d quiet=%d refend=%dms\n",
					ndirty, usince(since)/1000, ++nstale,
					phasename[epdphase], epdgen, epdlast, epdquiet,
					lastrefend ? usince(lastrefend)/1000 : -1);
			}
			wakeup(&epdr);
		}
		return phasename[epdphase];
	}
	age = usince(epdphaseus);
	if(age <= 6000000)
		return phasename[epdphase];
	epdabort = 1;
	if(lastwarn && usince(lastwarn) < 5000000)
		return phasename[epdphase];	/* no maximo 1 linha a cada 5 s */
	lastwarn = nowus();
	t = epdn + 1;
	print("epd: WATCHDOG phase=%s for %lud ms; aborting refresh #%d (%d)\n",
		phasename[epdphase], age, t, ++nwarn);
	return phasename[epdphase];
}

/*
 * Chamado pelo flushmemscreen (processo do wm/dis): so' conta a geracao
 * e acorda o kproc.  Nada de I/O de painel aqui -- quem desenha nao pode
 * esperar 1,2 s de waveform.
 *
 * O retangulo sujo vira a uniao dos flushes desde o ultimo refresh (o
 * log do round 63 mostra o tamanho real de cada acao); e' tambem o que
 * um partial vai precisar.  Se um refresh esta' em curso, conta em
 * ndirtyinref: com escalonamento cooperativo isso nao deveria acontecer
 * (o refresh nao chama sched), e o numero prova ou refuta.
 */
void
epdmarkdirty(int x0, int y0, int x1, int y1)
{
	epdflushcalls++;
	if(!epdok){
		epdflushnoepd++;
		return;
	}
	if(x1 <= x0 || y1 <= y0)
		return;			/* vazio: o wm manda isso no flush dele */
	if(x0 < 0 || y0 < 0 || x1 > EPDFBW || y1 > EPDFBH){
		if(nbadr++ < 5)
			print("epd: dirty rect off the screen (%d %d %d %d), clamp\n",
				x0, y0, x1, y1);
		if(x0 < 0)
			x0 = 0;
		if(y0 < 0)
			y0 = 0;
		if(x1 > EPDFBW)
			x1 = EPDFBW;
		if(y1 > EPDFBH)
			y1 = EPDFBH;
		if(x1 <= x0 || y1 <= y0)
			return;
	}
	if(ndirty == 0){
		if(epdn == 0)
			perfmark("ink1");	/* primeiro pixel desenhado (perf) */
		dirtyr[0] = x0;
		dirtyr[1] = y0;
		dirtyr[2] = x1;
		dirtyr[3] = y1;
		tfirstdirty = nowus();
	}else{
		if(x0 < dirtyr[0])
			dirtyr[0] = x0;
		if(y0 < dirtyr[1])
			dirtyr[1] = y0;
		if(x1 > dirtyr[2])
			dirtyr[2] = x1;
		if(y1 > dirtyr[3])
			dirtyr[3] = y1;
	}
	/*
	 * Aprendizado do silencio: se um refresh teve continuacao (marcas
	 * durante ele ou logo depois), a acao foi partida em duas -- o alvo
	 * sobe no proximo refresh.  Uma pausa longa entre acoes relaxa.
	 */
	if(epdinrefresh)
		epdsplit = 1;
	else if(lastrefend && usince(lastrefend) < 1500000)
		epdsplit = 1;
	if(prevdirtyus){
		ulong g;

		g = (ulong)(int)(nowus() - prevdirtyus);
		if(ndirty == 0)
			blastus = g;	/* primeira desta rajada */
		else{
			if(g > maxgapus)
				maxgapus = g;
			if(g >= 150000)
				ngap150++;
			if(g >= 400000)
				ngap400++;
		}
	}
	ndirty++;
	if(epdinrefresh)
		ndirtyinref++;
	tlastdirty = nowus();
	prevdirtyus = tlastdirty;
	epdgen++;
	wakeup(&epdr);
}

static int
epdcond(void *a)
{
	USED(a);
	return epdgen != epdlast || fadeleft > 0 || wipeleft > 0;
}

/*
 * Processo do painel.  Dorme no rendezvous ate' um flushmemscreen; quando
 * acorda, espera EPDQUIET ms de silencio *medidos no relogio* (do ultimo
 * `flushmemscreen` ate' agora) e manda uma imagem so'.  O wm desenha uma
 * acao em varios draws; um refresh por draw, alem de lento, deixaria a
 * imagem no meio do desenho.
 *
 * Duas versoes anteriores erraram aqui, e o log do round 63 mostra as
 * duas: (a) polling de 20 ms mesmo parado atrasava o desenho do wm no
 * silicio; (b) contar as proprias voltas de delay(2) em vez do relogio
 * fazia o "silencio de 100 ms" virar 3,6-6,8 s quando o wm trabalhava
 * entre dois flushes.  Agora: passo de 1 ms com sched(), e a saida e'
 * `usince(tlastdirty) >= EPDQUIET*1000`.
 */
/*
 * The screen has been quiet for a while: power the panel down, and run
 * the grey clean that the partials earned or show again a frame whose
 * refresh failed.  A clean that is held (battery guard) or that failed
 * stays due; idlems keeps it from being tried in a loop.
 */
static void
epdidle(void)
{
	int r;

	quietcap = 0;
	if(cleandue && !panelunk && cleanwait > 0){
		/* quiet, but not for long enough to flash the screen */
		idlems = cleanwait;
		cleanwait = 0;
		if(!hvon)
			return;
		qlock(&spibus);
		spierr = 0;
		hvoff();
		qunlock(&spibus);
		epdidleoffs++;
		if(panelunk)
			idlems = EPDIDLEMS;
		return;
	}
	if(panelunk || cleandue && !batlow()){
		epdforceclean = cleandue;
		epdlast = epdgen;
		r = refresh();
		epdforceclean = 0;
		if(r == Rfull)
			epdidlecleans++;
		idlems = panelunk && r == Rfail ? EPDIDLEMS : EPDRETRYMS;
		return;
	}
	idlems = EPDRETRYMS;
	if(!hvon)
		return;
	qlock(&spibus);
	spierr = 0;
	hvoff();
	qunlock(&spibus);
	epdidleoffs++;
	if(panelunk)
		idlems = EPDIDLEMS;
}

/*
 * Time to send the image?  When the client has been quiet for `quiet' ms,
 * counted from its last flush or from the end of the previous refresh,
 * whichever came later; or when the first drawing not yet shown is
 * epdmaxwait old, if at least one quiet window went by since the previous
 * refresh -- what arrived during a waveform is already old when it ends,
 * and the rest of that burst still has to fit in the same image.
 */
static int
quietover(int quiet)
{
	ulong base;
	int idle;

	quietcap = 0;
	idle = lastrefend == 0 || usince(lastrefend) >= quiet*1000;
	base = tlastdirty;
	if(base && usince(base) >= quiet*1000 && idle)
		return 1;
	if(epdmaxwait > 0 && ndirty > 0 && idle && usince(tfirstdirty) >= epdmaxwait*1000){
		quietcap = 1;
		return 1;
	}
	return 0;
}

char*
fullname(void)
{
	return epdfullmono == 2 ? "bypass" : epdfullmono ? "mono" : "grey";
}

/*
 * /dev/epdctl "wipe N": N times the whole glass black and then white, with
 * the black and white full, and then the screen again.  For a glass that
 * holds a charge, where a clean with the same image is not enough: every
 * pixel goes both ways, whatever it shows.
 */
enum {
	Wipemax	= 20,
	Wipems	= 1000,		/* rest between waveforms */
};

static int
solid(int white)
{
	static uchar homex[] = { 0x00, 0x00 };
	static uchar homey[] = { 0xdf, 0x01 };
	ulong row[ROWBYTES/4];
	int pass, y;

	memset(row, white ? 0xff : 0, sizeof row);
	phase(PH_INIT);
	hvoff();
	if(softinit(0) < 0)
		return -1;
	cmd1(0x3c, 0x01);
	phase(PH_PLANES);
	for(pass = 0; pass < 2; pass++){
		cmddata(0x4e, homex, sizeof homex);
		cmddata(0x4f, homey, sizeof homey);
		CS_LO();
		DC_LO();
		spibyte(pass == 0 ? 0x24 : 0x26);
		DC_HI();
		for(y = 0; y < PANELH && !epdabort; y++)
			spiwrite((uchar*)row, ROWBYTES);
		CS_HI();
	}
	if(spierr || epdabort)
		return -1;
	phase(PH_WAVE);
	cmd1(0x21, epdfullmono == 2 ? 0x40 : 0x00);
	cmd1(0x22, 0xf7);
	cmd(0x20);
	return waitidleus(MONOMAX*1000UL, "wipe");
}

/* in the kproc; the panel is unknown until the full at the end */
static void
wipe(void)
{
	int i, n, r;

	n = wipeleft;
	wipeleft = 0;
	print("epd: wipe %d\n", n);
	r = 0;
	epdinrefresh = 1;		/* the drawing waits for the end */
	for(i = 0; i < 2*n && r == 0; i++){
		qlock(&spibus);
		if(waserror()){
			wiping = 0;
			epdinrefresh = 0;
			qunlock(&spibus);
			nexterror();
		}
		spierr = 0;
		epdabort = 0;
		panelunk = 1;
		epdwarm = 0;
		ramsync = 0;
		wiping = 1;
		r = solid(i & 1);
		wiping = 0;
		phase(PH_SLEEP);
		poperror();
		qunlock(&spibus);
		tsleep(&up->sleep, return0, nil, Wipems);
	}
	epdinrefresh = 0;
	epdlast = epdgen;
	refresh();
	idlems = EPDIDLEMS;
	print("epd: wipe %s\n", r < 0 ? "failed" : "done");
}

void
epdwipe(int n)
{
	if(n < 1)
		n = 1;
	if(n > Wipemax)
		n = Wipemax;
	wipeleft = n;
	wakeup(&epdr);
}

/*
 * The fade test (/dev/epdctl "fadetest N"): one clean, then N partials
 * that invert a small block and nothing else, with no clean in between.
 * What the rest of the screen loses is the doing of the partials alone, so
 * two settings (partial, full) compare from two photos.  An even N gives
 * the block back; 0 is the clean alone.  Runs in the kproc, one step a
 * call.
 */
enum {
	Fadew	= 40,
	Fadeh	= 20,		/* over EPDFADEPX */
	Fademax	= 100,
	Fadems	= 1200,
};

static void
fadestep(void)
{
	uchar *fb, *p;
	int w, h, x, y;

	fb = screenfb(&w, &h);
	if(fb == nil || w < Fadew || h < Fadeh || panelunk){
		print("epd: fadetest: the screen is not ready\n");
		fadeleft = 0;
		return;
	}
	if(fadeleft == fademax){
		print("epd: fadetest %d full=%s partial=%s\n", fademax-1,
			fullname(), epdpulse ? "pulse" : "otp");
		cleandue = 1;
		epdforceclean = 1;
		epdlast = epdgen;
		refresh();
		epdforceclean = 0;
		goto next;
	}
	for(y = 0; y < Fadeh; y++){
		p = fb + y*w;
		for(x = 0; x < Fadew; x++)
			p[x] = ~p[x];
	}
	tsleep(&up->sleep, return0, nil, Fadems);
	cleandue = 0;
	npartfade = 0;
	npartall = 0;
	epdlast = epdgen;
	refresh();
	cleandue = 0;
	idlems = EPDIDLEMS;		/* the power-off EPDWIN left for later */
next:
	if(--fadeleft == 0)
		print("epd: fadetest done: take the photo\n");
}

void
epdfadetest(int n)
{
	if(n < 0 || n > Fademax)
		n = Fademax;
	n &= ~1;
	fademax = n + 1;	/* the clean, and the partials */
	fadeleft = n + 1;
	wakeup(&epdr);
}

void
epdkproc(void *arg)
{
	int gen, it;
	ulong tq;

	USED(arg);
	for(;;){
		phase(PH_SLEEP);
		if(epdok && wipeleft > 0){
			wipe();
			continue;
		}
		if(epdok && fadeleft > 0){
			fadestep();
			continue;
		}
		if(epdok && (hvon || cleandue || panelunk)){
			tsleep(&epdr, epdcond, nil, idlems);
			if(!epdcond(nil)){
				epdidle();
				continue;
			}
		}else
			sleep(&epdr, epdcond, nil);
		phase(PH_QUIET);
		if(epdsplit){
			/* a acao anterior precisou de 2 refreshes: segura mais */
			epdquiet *= 2;
			if(epdquiet > EPDQUIETMAX)
				epdquiet = EPDQUIETMAX;
			epdsplit = 0;
		}else if(lastrefend && usince(lastrefend) > 1500000 &&
		    epdquiet > epdquietbase){
			/*
			 * Acao nova depois de uma pausa: a anterior coube num
			 * refresh so', entao o alvo pode descer -- e' o que faz
			 * o silencio voltar rapido depois de uma acao que
			 * precisou de mais (pedido do usuario: 63.4).
			 */
			epdquiet -= 100;
			if(epdquiet < epdquietbase)
				epdquiet = epdquietbase;
		}
		it = 0;
		tq = nowus();
		for(;;){
			gen = epdgen;
			if(epdclockok)
				tsleep(&up->sleep, return0, nil, 10);	/* real sleep, not busy */
			else
				epdms(1);
			/*
			 * Cede a CPU: o wm desenha em outro processo, e enquanto
			 * ele roda o silencio tem que continuar contando no
			 * relogio (era o bug da prof2: o laco contava so' as
			 * *suas* voltas, entao "100 ms" viravam 3-7 s quando o
			 * wm estava ocupado entre dois flushes).
			 */
			sched();
			it++;
			if(quietover(epdquiet))
				break;
			if(epdabort)
				break;
			if(epdgen != gen && it > 50000)
				break;		/* trava de seguranca */
		}
		quietit = it;
		quietus = usince(tq);
		epdlast = epdgen;
		refresh();
		idlems = EPDIDLEMS;
		cleanwait = epdcleanms - EPDIDLEMS;
	}
}

/*
 * Liga/verifica o SYSTIMER UNIT0 (16 MHz) e calibra quanto vale uma
 * unidade de delay() neste silicio.  Sem isso o driver nao tem tempo real
 * -- delay(1) e' um laco de 20.000 voltas, medido em ~3-10 ms no §57.9.1.
 * Se o contador nao andar (QEMU sem o modelo, CONF zerado), epdclockok=0
 * e o driver volta ao comportamento antigo: nada de espera por timestamp.
 */
static void
clockprobe(void)
{
	volatile ulong *conf;
	ulong a, b, d, t, conf0;

	conf = (volatile ulong*)(SYSTIMER+STCONF);
	conf0 = *conf;
	*conf = conf0 | STCLKEN | STWORKEN;	/* clock + unidade 0 ligados */
	a = stsamp() == 0 ? *(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_LO) : 0;
	delay(1);
	b = stsamp() == 0 ? *(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_LO) : 0;
	epdclockok = a != b;
	if(!epdclockok){
		print("epd: systimer does not count (conf=%8.8ux->%8.8ux lo=%lud/%lud); "
			"times stay at 0\n", conf0, *conf, a, b);
		spius = 0;
		return;
	}
	epdbootus = nowus();
	spius = EPDUS;
	/*
	 * One delay(1) is the unit.  The 100-unit calibration this used to
	 * run was the single largest wait of the boot: at the measured
	 * 1 ms/unit (docs/port-plan.md §61.8) it cost 100 ms, and on a unit
	 * with the old 3.75 ms loop it cost 375 ms, to refine a number a
	 * single sample already gives within a few percent.
	 */
	t = nowus();
	delay(1);
	delay1us = usince(t);
	epdclockus = delay1us;
	print("epd: clock ok: systimer conf=%8.8ux->%8.8ux; delay(1)=%ludus (~%ludus/unit)\n",
		conf0, *conf, delay1us, delay1us);
}

/*
 * Chamado uma vez no boot (kdemoproc), antes do disinit.  Se o painel
 * nao responder, imprime o motivo e devolve -1 sem criar o kproc: o
 * resto do kernel nao depende dele.
 */
/*
 * Ha' trabalho de painel pendente (dirty desde o ultimo refresh) ou um
 * refresh em curso?  O roteiro de teste usa isto para sO' chamar fbdump()
 * com o painel quieto: o dump e' uma rajada longa no UART e um "epd: r#"
 * no meio corrompe o RLE.
 */
int
epdbusy(void)
{
	return ndirty > 0 || epdinrefresh != 0;
}

/*
 * /dev/epdctl "shown N": wait until all that was drawn before the call is on
 * the glass, for N ms at most.  Returns nil, or why it is not there.  A
 * refresh that failed is tried again by the kproc, so it is not the end of
 * the wait; a panel that was given up is.  Nor may a waveform be running
 * (panelunk): a later refresh, or a wipe, which the sleep would stop half way.
 */
char*
epdwaitshown(int ms)
{
	int want, i;
	ulong t;

	if(ms <= 0 || ms > EPDSHOWNMAX)
		ms = EPDSHOWNMAX;
	want = epdgen;
	t = nowus();
	for(i = 0; (int)(epdshown - want) < 0 || panelunk || wipeleft > 0; i++){
		if(!epdok)
			return "the panel is off";
		if((epdclockok ? usince(t)/1000 : i*EPDSHOWNPOLL) >= ms){
			print("epd: a drawing is not on the glass after %d ms (phase=%s fails=%lud)\n",
				ms, phasename[epdphase], epdfails);
			return "the panel did not show it in time";
		}
		tsleep(&up->sleep, return0, nil, EPDSHOWNPOLL);
	}
	return nil;
}

int
epdinit(void)
{
	int rev, idle;
	ulong t0, tt, tp, tpin, tprobe, tsoft, tspi;

	epdok = 0;
	epdlast = 0;

	clockprobe();
	t0 = nowus();

	/* trilhos: painel ligado, cartao SD alimentado e desselecionado */
	gpioconf(PEPD_EN, 0, 0);
	gpioout(PEPD_EN, 1);
	gpioconf(PSD_EN, 0, 0);
	gpioout(PSD_EN, 1);
	gpioconf(PSD_CS, 0, 0);
	gpioout(PSD_CS, 1);
	/* the rail settle: the vendor sequence waits PWRMS delay() units;
	 * EPDFAST cuts the count (20 units, ~10-20 ms on the glass) instead
	 * of replacing the units with real ms -- QEMU's unit is ~30 us, so a
	 * real-ms wait would look slower there and hide the gain. */
	delay(EPDFAST ? 20 : PWRMS);
	tt = nowus();

	/* pinos do painel; RST ja' em nivel alto e CS/DC baixos */
	gpioconf(PSCK, 0, 0);
	gpioout(PSCK, 0);
	gpioconf(PMOSI, 0, 0);
	gpioout(PMOSI, 0);
	gpioconf(PCS, 0, 0);
	gpioout(PCS, 1);
	gpioconf(PDC, 0, 0);
	gpioout(PDC, 0);
	gpioconf(PRST, 0, 0);
	gpioout(PRST, 1);
	gpioconf(PBUSY, 1, 1);
	delay(EPDFAST ? 2 : 10);
	tp = nowus();

	rev = readrev();
	idle = busyidle();
	tpin = nowus();

	if(rev == REV_SSD2677 || ((rev == 0x00 || rev == 0xff) && idle == 1)){
		print("epd: probe REV(0x70)=%2.2ux busy_idle=%d\n", rev, idle);
		print("epd: SSD2677 controller (no driver) or the panel does not answer; going on without e-ink\n");
		return -1;
	}
	/*
	 * The panel is brought up by the first refresh, which runs the full
	 * vendor softinit (reset + SW reset + the two FILLs) with the frame
	 * already drawn; epdinit does not run it again.
	 */
	tprobe = nowus();
	epdok = 1;
	/*
	 * SPI2: autoteste sempre (mede o barramento com o painel desselecionado);
	 * com EPDSPI=1 ele passa a valer nos refreshes, com fallback pelo BUSY.
	 */
	spiprobe();
	tspi = nowus();
	tsoft = tprobe;

	/*
	 * One line with the cost of every step.  The line comes AFTER the
	 * measurements and the descriptive prints come after it, so the UART
	 * time of a message never lands inside a stage.
	 */
	if(epdclockok)
		print("epd: init clock=%ludus pwr=%ludus pins=%ludus probe=%ludus soft=%ludus spi=%ludus total=%ludus delayus=%ludus\n",
			epdclockus, tt-t0, tp-tt, tpin-tp, tsoft-tpin, tspi-tsoft,
			tspi-t0, delay1us);
	else
		print("epd: init (no clock: stages at 0)\n");

	print("epd: pins sck=%d mosi=%d cs=%d dc=%d rst=%d busy=%d en=%d sd_en=%d sd_cs=%d\n",
		PSCK, PMOSI, PCS, PDC, PRST, PBUSY, PEPD_EN, PSD_EN, PSD_CS);
	print("epd: probe REV(0x70)=%2.2ux busy_idle=%d\n", rev, idle);
	print("epd: SSD1677 800x480 4 tons, init ok (perf %s)\n", EPDVER);
	return 0;
}
