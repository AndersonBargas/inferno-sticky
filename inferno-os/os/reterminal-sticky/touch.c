/*
 * Seeed reTerminal Sticky capacitive touch: GT911 on the I2C of GPIOs 2
 * (SCL) and 3 (SDA), bit-banged.  INT on GPIO21, RST on GPIO41 and EN on
 * GPIO42 (touch rail, active high -- solar_os's board_init drives 42 high,
 * see docs/port-plan.md §57).
 *
 * Why bit-bang: the kernel has no I2C driver and no interrupts, and the
 * GT911 accepts 0 to 400 kHz.  One edge every microdelay(3) (~3 us at
 * 80 MHz) gives ~160 kHz, comfortable and independent of the I2C0
 * peripheral.  Open drain is emulated: to release the line, the output is
 * disabled (GPIO_ENABLE=0) and the internal pull-up pulls it to 1; to pull
 * it to 0, the latch goes to 0 and the output is enabled.  Thus there is
 * no contention when the GT911 holds SDA during ACK or SCL during clock
 * stretching.
 *
 * The bit-bang engine (pads, transaction, lock and bus recovery) lives in
 * i2c.c, which also serves the sensor bus (SCL=GPIO0/SDA=GPIO1).  Only the
 * GT911 probe/script and the 16-bit register wrappers live here.
 *
 * The wm opens /dev/pointer in Wmlib's `startinput` and stays reading; each
 * mousetrack() here wakes that read (os/port/devpointer.c).  The event
 * comes out in the format "m%11d %11d %11d %11lud " -- 49 bytes, 12 per
 * field (11 digits + separator), see pointerread.  The position is in the
 * Inferno screen space, 400x240.
 *
 * Address: the GT911 picks 0x5D or 0x14 from the INT level at reset.  We
 * try 0x5D with INT low (the normal case on this board) and, if the
 * product ID does not come back, 0x14 with INT high.  The product ID is at
 * 0x8140 and must be "911" (bytes 39 31 31 00).
 *
 * Mapping: the Sticky mounts the sensor "lying down" -- raw coordinates are
 * portrait (x 0..479, y 0..799) and the panel is landscape 800x480.  The
 * reference driver (solar_os, rotation=2 and swap_xy=1 bindings) does
 *     px = 799 - rawy,  py = 479 - rawx
 * and Inferno's framebuffer is 400x240: we divide by 2, with clamping.  If
 * 0x8048 says something else (for example 800x480, sensor mounted in
 * landscape), we use identity and the log shows both hypotheses.
 *
 * Fallback: if the GT911 does not answer at either address, `touchok=0`,
 * the kproc sleeps and shell/wm/e-ink/PSRAM continue as before.  In
 * operation, if I2C fails many times in a row, the kproc clears `touchok`
 * instead of flooding the console, and tries the chip again with a
 * growing interval (RETRYMIN..RETRYMAX).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

enum {
	/* pinos (Seeed "Hardware Overview") */
	PSCL		= BOARD_I2C1_SCL,
	PSDA		= BOARD_I2C1_SDA,
	PINT		= BOARD_TOUCH_INT,
	PRST		= BOARD_TOUCH_RST,
	PEN		= BOARD_TOUCH_EN,

	/* tempos: delay() ~1 ms e microdelay() ~1 us (clock.c, 80 MHz) */
	PWRMS		= 50,	/* EN alto -> reset */
	RSTMS		= 10,	/* RST em nivel baixo */
	BOOTMS		= 60,	/* RST alto -> firmware e latch do endereco */
	RELEASEMS	= 50,	/* INT solto -> 1a leitura */
	RETRYMS		= 5,

	I2CDELAY	= 3,	/* microdelay por flanco (~160 kHz) */
	I2CDELAY_SLOW	= 12,	/* ~40 kHz, se o barramento estiver marginal */

	/* GT911 */
	A5D		= 0x5d,
	A14		= 0x14,
	REGPROD		= 0x8140,	/* "911" */
	REGMAX		= 0x8048,	/* xmax, ymax (2 bytes cada, LE) */
	REGSTAT		= 0x814e,	/* bit7 = buffer pronto, bits3:0 = pontos */
	REGPTS		= 0x814f,	/* ponto 0: id, xl, xh, yl, yh, size... */
	NPOINT		= 10,
	POINTSZ		= 8,

	/* tela e painel */
	PANELW		= BOARD_PANEL_W,
	PANELH		= BOARD_PANEL_H,

	/* mapas possiveis (escolhido no init; ver touchmap) */
	TMIDENT		= 0,
	TM180		= 1,
	TMSWAP		= 2,
	TMSWAP180	= 3,

	/* log: primeiros eventos completos, depois so' trocas/1 em 100 */
	NLOG		= 12,

	/* timeouts seguidos do i2c que desligam o touch (ver touchkproc) */
	NTMOFAIL	= 3,

	/*
	 * Wake em ocioso e recuperacao (round 72 §71, refeito no round 77).
	 *
	 * Os prazos sao em TEMPO, nao em polls: no silicio o kproc do touch
	 * fazia ~5,6 polls por segundo, nao 50 (o `i < 10' do laco
	 * multiplicava o round-robin de ~10 kprocs), entao os 250 polls do
	 * WAKEIDLE viravam ~45 s e o auto-rearme de 12 wakes virava ~9 min.
	 * O relogio e' o SYSTIMER (beatnowus); sem ele um relogio falso
	 * anda 20 ms por poll (so' o QEMU, que nao tem touch).
	 */
	WAKEIDLEMS	= 5000,	/* sem report por 5 s -> pulso de wake */
	STUCKMS		= 2000,	/* down sem up por 2 s -> release + rearme */
	/*
	 * Round 82: era 6 (~30 s).  Cada rearme e' um ciclo de EN+reset+
	 * config do GT911 (~1,4 s de delay() ocupado) + ~6 linhas de print
	 * (~2 s de Dis no silicio): a cada 30 s parado a interface congelava
	 * por ~3 s.  Com 24 (~2 min) o custo cai 4x e a recuperacao continua
	 * existindo; o wake de 5 s em 5 s (barato) e o watchdog do gesto
	 * (STUCKMS) seguem sendo as defesas rapidas.  Ver docs/port-plan.md
	 * §82.
	 *
	 * TOUCHWAKERETRY (baseline session) overrides the count from the
	 * Makefile so the stall tests can force a rearm on every idle wake
	 * (TOUCHWAKERETRY=1) and measure what the user sees during it.
	 */
#ifndef TOUCHWAKERETRY
#define TOUCHWAKERETRY	24
#endif
	WAKERETRY	= TOUCHWAKERETRY,	/* 24 wakes (~2 min) sem toque -> rearme */
	POLLMS		= 20,	/* relogio falso: 1 poll = 20 ms */
};

/* estado exportado: com touchok=0 o kproc do touch dorme (custo zero) */
int	touchok;

/*
 * Knob de diagnostico (round 77): "echo touchwake off > /dev/i2cctl"
 * desliga o pulso de wake automatico sem parar o polling.  Serve para
 * separar "o wake atrapalha o report" de "o chip dorme sozinho".
 */
int	touchwakeon = 1;

/*
 * Intervalo do wake de ocioso (round 83).  Era a constante WAKEIDLEMS; o
 * perfil de energia escolhe: 5 s no equilibrado (o de sempre), 10 s no
 * economico e (desde 2026-12-18) 5 s tambem no desempenho, ver profile.c.  E' o que decide quanto tempo depois de
 * uma pausa o primeiro toque pode demorar a aparecer: o GT911 entra em
 * green mode sozinho e o INT so' volta com um pulso de wake -- com 1 s o
 * "acordar" e' quase imperceptivel, com 10 s o dedo pode esperar.
 */
static int touchwakems = WAKEIDLEMS;
/*
 * Set while touchwake() polls right after its INT pulse.  The pulse makes
 * the GT911 emit a report, and with no finger on the glass that report
 * can be the LAST touch again (the point still in its buffer): processed
 * as a press, it is a phantom tap on the previous key -- "space types a
 * letter, Delete types another one" in the field test.  During the wake
 * a point is dropped unless a press is already open; a real finger keeps
 * reporting and the next ordinary poll (10 ms later) takes it.  Releases
 * are still processed (that is what the wake is for).
 */
static int touchinwake;
static ulong touchechoes;
#ifdef FAULTTEST
static int touchechoed;		/* dropped, and no press or release since */
#endif

/* light sleep (touchsuspend/touchresume) */
static int touchparked;		/* the kproc leaves the chip alone */
static int touchrearmdue;	/* the kproc rearms the chip (it did not wake) */
static char *touchwhy;		/* who asked (nil: after a light sleep) */

/*
 * A GT911 that stopped answering is tried again by the kproc, without
 * waiting for an `echo touch': after RETRYMIN, then twice as long after
 * each failure, up to RETRYMAX.  Each try is an EN cycle, a reset and the
 * probe, ~1.5 s.  A chip that never answered since the boot (QEMU, no
 * panel fitted) gets only RETRYNEVER tries.
 */
enum {
	RETRYMIN	= 10000,	/* ms */
	RETRYMAX	= 300000,
	RETRYNEVER	= 3,
};
static int touchever;		/* it answered at least once */
static int touchtries;		/* failed tries since it went off */
static int touchretryms = RETRYMIN;	/* the current backoff */
static int touchback;		/* times it came back by itself */
static int touchslept;		/* the GT911 got the sleep command */
static ulong touchsleptms;

void
touchwakeset(int ms)
{
	if(ms < 200)
		ms = 200;
	touchwakems = ms;
}

/*
 * Desligar o touch em runtime nao pode virar um laco de delay()+sched():
 * sem preempcao isso queimaria metade da CPU para sempre.  O kproc dorme
 * num rendezvous e so' acorda quando `touchrevive()` rearma o GT911
 * ("echo touch > /dev/i2cctl", ver devsensors.c).
 */
static Rendez touchrdv;

static int
touchasked(void *arg)
{
	USED(arg);
	return touchrearmdue;
}
static int touchmode = TMSWAP180;

/* ultimo ponto injetado, na tela do Inferno */
static int touchb;
static int touchx, touchy;
static int touchnev;		/* eventos (relatorios com ponto) vistos */
static int touchwakecnt;	/* wakes sem nenhum toque (auto-rearme) */
static int touchwaketmo;	/* idle wakes whose GT911 read failed (I2C) */
static int touchquiet;		/* >0: o touchinit do rearme nao imprime o
				 * probe (round 82: 4 prints = ~1,3 s de Dis
				 * a cada rearme de ~2 min) */
static ulong touchlastus;	/* beatnowus() do ultimo report (down ou up) */
static ulong touchlastwake;	/* beatnowus() do ultimo pulso de wake */
static ulong touchfakeus;	/* relogio falso quando o SYSTIMER nao anda */
static int touchreportseq;	/* todo report (inclusive up) -> seq */
static int touchdowns, touchups;	/* contadores do log/status */
static int touchstuck;		/* releases sinteticos (down sem up) */
static int touchmulti;		/* reports com mais de 1 ponto (log) */

static struct {
	int	addr;
	int	xmax;
	int	ymax;
} gt;

/*
 * Relogio do touch: o SYSTIMER ja' esta' ligado pelo epdinit (o touch sobe
 * depois dele).  Se ele nao estiver andando (QEMU sem epd, SYSTIMER
 * parado), um contador falso anda POLLMS por poll -- o suficiente para os
 * prazos nao virarem zero e o laco nao disparar wake/rearme em rajada.
 */
static ulong
touchnow(void)
{
	ulong v;

	v = beatnowus();
	if(v != 0){
		touchfakeus = v;
		return v;
	}
	touchfakeus += POLLMS*1000;
	return touchfakeus;
}

/* todo status com bit7 (down, move ou release) passa por aqui */
static void
touchreport(void)
{
	touchreportseq++;
	touchlastus = touchnow();
}

/*
 * us since a touchnow() of the past.  The difference is modulo 2^32, and
 * as an int it went negative past 2^31 us (35.8 min): it saturates (the
 * same defect held the refresh of the panel, epd.c usince).
 */
static int
touchsince(ulong t)
{
	ulong d;

	d = touchnow() - t;
	if(d > 0x7FFFFFFFUL)
		return 0x7FFFFFFF;
	return (int)d;
}

static int
touchage(void)
{
	return touchsince(touchlastus);
}

static int
touchwakeage(void)
{
	return touchsince(touchlastwake);
}

/*
 * O motor de bit-bang, os pads e as transacoes moram em i2c.c -- o mesmo
 * driver que os sensores usam, com um lock por barramento.  Este arquivo
 * so' escolhe o barramento do touch e os registradores de 16 bits do
 * GT911 (os sensores usam registrador de 8 bits).
 *
 *   gpioconf()/gpioout()/gpioread()  ->  i2cpinconf()/i2cpinset()/i2cpinread()
 *   busreset()                       ->  i2cbusreset(I2CTOUCH)
 *   i2cdly                           ->  i2cslow(I2CTOUCH, us)
 */
#define	I2CBUS	I2CTOUCH

static int
regread(int addr, int reg, uchar *buf, int n)
{
	return i2cread(I2CBUS, addr, reg, 2, buf, n);
}

static int
regwrite(int addr, int reg, uchar *buf, int n)
{
	return i2cwrite(I2CBUS, addr, reg, 2, buf, n);
}

static void
busreset(void)
{
	i2cbusreset(I2CBUS);
}

/*
 * Reset com o INT no nivel que escolhe o endereco.  A sequencia e' a do
 * driver de referencia (solar_os/gt911.c): RST baixo 10 ms com o INT
 * dirigido, RST alto 60 ms (firmware sobe e trava o endereco) e so'
 * entao o INT e' solto para virar a saida de interrupcao do chip.
 */
static void
gtreset(int intlevel)
{
	i2cpinconf(PINT, 0, 0);
	i2cpinset(PINT, intlevel);
	i2cpinset(PRST, 0);
	delay(RSTMS);
	i2cpinset(PRST, 1);
	delay(BOOTMS);
	i2cpinconf(PINT, 1, 1);		/* entrada com pull-up = solto */
	delay(RELEASEMS);
}

static int
gtprobe(int addr)
{
	uchar id[4];
	int i;

	gt.addr = addr;
	for(i = 0; i < 3; i++){
		if(regread(addr, REGPROD, id, 4) == 0)
			break;
		delay(RETRYMS);
	}
	if(i == 3){
		print("touch: address 0x%.2ux no ACK\n", addr);
		return -1;
	}
	if(id[0] == '9' && id[1] == '1' && id[2] == '1'){
		print("touch: GT911 at 0x%.2ux, product \"911\" (%2.2ux %2.2ux %2.2ux %2.2ux)\n",
			addr, id[0], id[1], id[2], id[3]);
		return 0;
	}
	print("touch: 0x%.2ux answered product %2.2ux %2.2ux %2.2ux %2.2ux (not a GT911)\n",
		addr, id[0], id[1], id[2], id[3]);
	return -1;
}

/*
 * Normaliza um eixo cru para 0..max-1 do painel.  O 0x8048 diz o
 * maximo; se o registrador nao vier (0), cai no default do chamador.
 */
static int
scale(int v, int rawmax, int panel)
{
	if(v < 0)
		v = 0;
	if(rawmax <= 0)
		rawmax = panel;
	if(v > rawmax)
		v = rawmax;
	v = v*panel/rawmax;
	if(v < 0)
		v = 0;
	if(v >= panel)
		v = panel-1;
	return v;
}

/*
 * Converte (rawx, rawy) em (px, py) do painel 800x480.
 *
 * A Sticky usa o mapa TMSWAP180: px = 799 - rawy, py = 479 - rawx.  Os
 * outros tres mapas ficam aqui porque o log do primeiro toque imprime
 * todos -- se a unidade vier com o sensor montado de outro jeito, o
 * numero na tela diz qual trocar (uma constante em touchmode).
 */
static void
touchmap(int rawx, int rawy, int mode, int *px, int *py)
{
	int x, y;

	switch(mode){
	case TMIDENT:
		x = scale(rawx, gt.xmax, PANELW);
		y = scale(rawy, gt.ymax, PANELH);
		break;
	case TM180:
		x = PANELW-1 - scale(rawx, gt.xmax, PANELW);
		y = PANELH-1 - scale(rawy, gt.ymax, PANELH);
		break;
	case TMSWAP:
		x = scale(rawy, gt.ymax, PANELW);
		y = scale(rawx, gt.xmax, PANELH);
		break;
	default:
		x = PANELW-1 - scale(rawy, gt.ymax, PANELW);
		y = PANELH-1 - scale(rawx, gt.xmax, PANELH);
		break;
	}
	*px = x;
	*py = y;
}

static void
touchscreen(int px, int py, int *sx, int *sy)
{
	int x, y, scrw, scrh;


	/* the logical screen follows the scale (screen.c) */
	scrw = PANELW/scrscale;
	scrh = PANELH/scrscale;
	x = px/scrscale;
	y = py/scrscale;
	if(x < 0)
		x = 0;
	if(x >= scrw)
		x = scrw-1;
	if(y < 0)
		y = 0;
	if(y >= scrh)
		y = scrh-1;
	*sx = x;
	*sy = y;
}


#ifdef TOUCHDIAG
/*
 * Diagnostico do touch no silicio (make image ... TOUCHDIAG=1).
 *
 * O probe responde ("911"), o config de OTP e' sadio, o chip acorda e
 * emite pulsos de release, mas o dedo nao aparece nos reports.  O
 * roteiro REPETE um ciclo de fases; cada fase comeca com um power-cycle
 * do trilho EN (so' um power-on recarrega o config de OTP -- um RST nao
 * recarrega as escritas com Config_Fresh), depois aplica o threshold da
 * vez e polla:
 *
 *   fase 0: OTP 80/60 (controle)
 *   fase 1: 40/20    fase 2: 20/10   fase 3: 10/5
 *   fase 4: 5/2      fase 5: 2/1     fase 6: 1/1 (noise check)
 *
 * O evento imprime os 8 bytes crus, as DUAS ordens de byte (LE e BE),
 * o status antes/depois do clear (0x814E <- 0) e uma segunda leitura do
 * ponto depois do clear.  Se o dedo aparecer em qualquer fase, o log
 * diz o threshold e a ordem certa.
 */
#define PHASEDLY 40
#define PHASE0DLY 100		/* a fase 0 espera o boot/wm e o dedo chegar */
#define NPHASE 4

static int touchdiagseen;	/* ja' vimos um ponto de verdade */
static int touchdiagrel;	/* ja' vimos pulso de release */
static int touchdiagwakes;	/* wakeups/resets por INT ja' feitos */
static int touchdiagbits;	/* reports com bit7 vistos (rate limit) */
static int touchdiagnev;	/* eventos com ponto (n>0) */
static int touchdiaglastint = -1;	/* ultimo nivel do INT (borda) */
static int touchphase = -1;	/* fase do roteiro */
static int touchphasetick;
static int touchcycle;		/* volta do roteiro */
static uchar cfgorig[186];	/* config original (snapshot do init) */
static int cfgorigok;

static int
phasedly(int n)
{
	if(n == 0)
		return PHASE0DLY;	/* baseline, sem dedo */
	if(n == 1)
		return PHASE0DLY*4;	/* janela de toque */
	return PHASEDLY;
}

static int
gtread1(int reg)
{
	uchar b;

	if(regread(gt.addr, reg, &b, 1) < 0)
		return -1;
	return b;
}

static int
touchdiagst(void)
{
	uchar st;

	if(regread(gt.addr, REGSTAT, &st, 1) < 0)
		return -1;
	return st;
}

/*
 * Dump do config (186 bytes de 0x8047) e conserto se npts==0 ou
 * checksum ruim (regrava o bloco com npts=5, checksum novo e
 * Config_Fresh=1 -- a escrita vale ate' o proximo power-on).
 */
static void
touchdiagcfg(void)
{
	uchar c[186];
	int i, sum, chk;

	if(regread(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: diag cfg: read failed\n");
		return;
	}
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	chk = ((~sum) + 1) & 0xff;
	print("touch: diag cfg ver=%2.2ux max=%dx%d npts=%d msw1=%2.2ux msw2=%2.2ux\n",
		c[0], c[1] | c[2]<<8, c[3] | c[4]<<8, c[5] & 0x0f, c[6], c[7]);
	print("touch: diag cfg x2y=%d y2y=%d x2x=%d trig=%d touchlvl=%d leavelvl=%d lowpwr=%d refresh=%d xth=%d yth=%d\n",
		(c[6]>>4)&1, (c[6]>>7)&1, (c[6]>>6)&1, c[6]&3,
		c[12], c[13], c[14], c[15], c[16], c[17]);
	print("touch: diag cfg chk=%2.2ux calc=%2.2ux fresh=%d %s\n",
		c[184], chk, c[185], c[184] == chk ? "ok" : "BAD");
	if((c[5] & 0x0f) == 0 || c[184] != chk){
		c[5] = (c[5] & 0xf0) | 5;
		sum = 0;
		for(i = 0; i < 184; i++)
			sum += c[i];
		c[184] = ((~sum) + 1) & 0xff;
		c[185] = 1;
		if(regwrite(gt.addr, 0x8047, c, sizeof c) == 0)
			print("touch: diag cfg regravado npts=%d chk=%2.2ux\n",
				c[5] & 0x0f, c[184]);
		else
			print("touch: diag cfg: write failed\n");
	}
}

/*
 * Wakeup por INT alto do datasheet: 3 ms dirigindo 1, depois entrada
 * flutuante, e 5 leituras (depois de um wake o chip emite um pulso de
 * release por ciclo ate' o host ler 3 ciclos).
 */
static void
touchdiagwake(char *why)
{
	int i, st;
	uchar z;

	print("touch: diag wake[%s] int=%d st=%d\n", why, i2cpinread(PINT), touchdiagst());
	i2cpinconf(PINT, 0, 0);
	i2cpinset(PINT, 1);
	delay(3);
	i2cpinconf(PINT, 1, 0);
	delay(10);
	for(i = 0; i < 5; i++){
		st = touchdiagst();
		print("touch: diag wake[%s] read %d st=%2.2ux int=%d\n",
			why, i, st, i2cpinread(PINT));
		if(st > 0 && (st & 0x80)){
			z = 0;
			regwrite(gt.addr, REGSTAT, &z, 1);
			touchdiagrel = 1;
		}
		delay(10);
	}
}

static void
touchdiagreset(void)
{
	int i, st;

	print("touch: diag reset (wakeup by RST) attempt %d\n", ++touchdiagwakes);
	gtreset(0);			/* INT baixo -> 0x5D */
	for(i = 0; i < 3; i++){
		st = touchdiagst();
		print("touch: diag reset read %d st=%2.2ux int=%d\n",
			i, st, i2cpinread(PINT));
		delay(20);
	}
}

static void
touchdiagclear(void)
{
	uchar st, z;

	if(regread(gt.addr, REGSTAT, &st, 1) == 0 && (st & 0x80)){
		z = 0;
		regwrite(gt.addr, REGSTAT, &z, 1);
	}
}

/*
 * Power-cycle do trilho do touch (EN baixo 200 ms, alto, reset).  So' um
 * power-on recarrega o config de OTP: um RST nao recarrega as escritas
 * com Config_Fresh.  Cada fase comeca assim para nao herdar o threshold
 * da fase anterior.
 */
static void
touchpowercycle(void)
{
	uchar c[186];
	int i;

	i2cpinset(PEN, 0);
	delay(200);
	i2cpinset(PEN, 1);
	delay(PWRMS);
	gtreset(0);
	delay(20);
	/* volta ao snapshot do init (nao so' aos 3 campos): as escritas
	 * ficam gravadas no chip, entao cada fase tem que partir do mesmo
	 * config, senao uma fase contamina a seguinte */
	if(cfgorigok){
		for(i = 0; i < 186; i++)
			c[i] = cfgorig[i];
		c[185] = 1;
		regwrite(gt.addr, 0x8047, c, sizeof c);
		delay(20);
	}
	touchdiagclear();
}

/*
 * Restaura o config original do painel (touchlvl=80, leavelvl=60,
 * lowpwr=3 -- os valores lidos antes de qualquer escrita).  As escritas
 * com Config_Fresh=1 ficam gravadas no chip (sobrevivem a power-cycle),
 * entao as fases do diagnostico PRECISAM desfazer o que mudaram.
 */
static void
touchdiagrestore(void)
{
	uchar c[186];
	int i, sum;

	if(regread(gt.addr, 0x8047, c, sizeof c) < 0)
		return;
	if(c[12] == 80 && c[13] == 60 && (c[14] & 0x0f) == 3)
		return;
	print("touch: restoring the original config (lvl 80/60 lowpwr 3; was %d/%d/%d)\n",
		c[12], c[13], c[14] & 0x0f);
	c[12] = 80;
	c[13] = 60;
	c[14] = (c[14] & 0xf0) | 3;
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	c[184] = ((~sum) + 1) & 0xff;
	c[185] = 1;
	if(regwrite(gt.addr, 0x8047, c, sizeof c) == 0){
		delay(20);
		print("touch: config restored chk=%2.2ux\n", c[184]);
	}
}

/* Dump dos registradores de canal/gain do config (0x8059..0x8078). */
static void
touchdiagcfg2(void)
{
	uchar c[32];
	int i;

	if(regread(gt.addr, 0x8059, c, sizeof c) < 0){
		print("touch: diag cfg2: read failed\n");
		return;
	}
	print("touch: diag cfg2");
	for(i = 0; i < (int)sizeof c; i++)
		print(" %2.2ux=%2.2ux", 0x8059+i, c[i]);
	print("\n");
	print("touch: diag cfg2 drvA=%2.2ux drvB=%2.2ux sensor=%2.2ux freqA=%2.2ux freqB=%2.2ux bitfreq=%2.2ux txg=%2.2ux rxg=%2.2ux dump=%2.2ux\n",
		c[0x8062-0x8059], c[0x8063-0x8059], c[0x8064-0x8059],
		c[0x8065-0x8059], c[0x8066-0x8059],
		c[0x8067-0x8059], c[0x806b-0x8059], c[0x806c-0x8059],
		c[0x806d-0x8059]);
}

/*
 * O firmware do GT911 pode PEDIR coisas ao host pelo registrador 0x8043
 * (0x01 config, 0x02 backup ref, 0x03 reset, 0x04 main clock; 0x00/0xFF
 * ocioso).  O driver Linux responde e escreve 0x00 em 0x8043.  Se o chip
 * estiver esperando resposta, pode nao varrer o sensor -- entao o diag
 * le', atende e loga.
 */
static void
touchhandlefwreq(void)
{
	uchar b[8], z = 0;
	int req, i;

	req = gtread1(0x8043);
	if(req < 0){
		print("touch: fwreq: read failed\n");
		return;
	}
	if(req == 0x00 || req == 0xff || req == 0x06){
		print("touch: fwreq=%2.2ux (idle)\n", req);
		return;
	}
	print("touch: fwreq=%2.2ux (01=config 02=bakref 03=reset 04=mainclk)\n", req);
	switch(req){
	case 0x01: {
		uchar c[186];

		if(regread(gt.addr, 0x8047, c, sizeof c) == 0){
			c[185] = 1;
			if(regwrite(gt.addr, 0x8047, c, sizeof c) == 0)
				print("touch: fwreq config answered (chk=%2.2ux)\n", c[184]);
		}
		break;
	}
	case 0x02:
		for(i = 0; i < (int)sizeof b; i++)
			b[i] = gtread1(0x99D0 + i);
		print("touch: fwreq bakref read: %2.2ux %2.2ux %2.2ux %2.2ux\n",
			b[0], b[1], b[2], b[3]);
		break;
	case 0x03:
		gtreset(0);
		break;
	case 0x04:
		for(i = 0; i < 6; i++)
			b[i] = gtread1(0x8020 + i);
		if(regwrite(gt.addr, 0x8020, b, 6) == 0)
			print("touch: fwreq mainclk regravado: %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux\n",
				b[0], b[1], b[2], b[3], b[4], b[5]);
		break;
	}
	regwrite(gt.addr, 0x8043, &z, 1);
}

/* Le' o config, troca os bits (val & mask) do byte em `off', grava. */
static int
cfgbyte(int off, int val, int mask, char *what)
{
	uchar c[186];
	int i, sum, idx;

	idx = off - 0x8047;
	if(idx < 0 || idx >= 184){
		print("touch: cfgbyte: offset %2.2x outside the config\n", off);
		return -1;
	}
	if(regread(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: cfgbyte %s: read failed\n", what);
		return -1;
	}
	c[idx] = (c[idx] & ~mask) | (val & mask);
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	c[184] = ((~sum) + 1) & 0xff;
	c[185] = 1;
	if(regwrite(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: cfgbyte %s: write failed\n", what);
		return -1;
	}
	delay(20);
	print("touch: cfgbyte %s: %2.2ux = %2.2ux (mask %2.2ux)\n",
		what, off, c[idx], mask);
	return 0;
}

/*
 * Le' o config atual, troca os campos pedidos, refaz o checksum e grava
 * com Config_Fresh=1.  lowpwr/tlevel/llevel < 0 mantem o valor lido.
 */
static int
cfgvariant(int lowpwr, int tlevel, int llevel, char *what)
{
	uchar c[186], r[186];
	int i, sum;

	if(regread(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: phase %s: cfg read failed\n", what);
		return -1;
	}
	if(lowpwr >= 0)
		c[14] = (c[14] & 0xf0) | (lowpwr & 0x0f);
	if(tlevel >= 0)
		c[12] = tlevel;
	if(llevel >= 0)
		c[13] = llevel;
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	c[184] = ((~sum) + 1) & 0xff;
	c[185] = 1;
	if(regwrite(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: phase %s: cfg write failed\n", what);
		return -1;
	}
	delay(20);
	if(regread(gt.addr, 0x8047, r, sizeof r) == 0)
		print("touch: phase %s: cfg lowpwr=%d touchlvl=%d leavelvl=%d chk=%2.2ux fresh=%d\n",
			what, r[14] & 0x0f, r[12], r[13], r[184], r[185]);
	else
		print("touch: phase %s: cfg re-read failed\n", what);
	return 0;
}

/* Le' status + NPOINT pontos (80 bytes) sem limpar.  -1 so' em erro. */
static int
touchdiagread(int *stp, uchar *p)
{
	uchar st;
	int i;

	if(regread(gt.addr, REGSTAT, &st, 1) < 0)
		return -1;
	for(i = 0; i < NPOINT*POINTSZ; i++)
		p[i] = 0;
	if(regread(gt.addr, REGPTS, p, NPOINT*POINTSZ) < 0)
		return -1;
	*stp = st;
	return 0;
}

static int
touchdiagpoll(int tick)
{
	uchar p[NPOINT*POINTSZ];
	int st, i, n, xi, yi, px, py, sx, sy;

	if(touchdiagread(&st, p) < 0)
		return -1;
	n = st & 0x0f;
	if(n > NPOINT)
		n = NPOINT;
	xi = p[1] | p[2]<<8;
	yi = p[3] | p[4]<<8;
	/* borda do INT: pega toque curto mesmo que o bit7 nao venha */
	{
		int lvl = i2cpinread(PINT);

		if(lvl != touchdiaglastint){
			if(touchdiaglastint >= 0)
				print("touch: diag INT %d->%d t=%d cycle=%d phase=%d st=%2.2ux n=%d xy=%d,%d\n",
					touchdiaglastint, lvl, tick, touchcycle,
					touchphase, st, n, xi, yi);
			touchdiaglastint = lvl;
		}
	}
	if(st & 0x80){
		uchar z, q[POINTSZ];
		int st2, st3, xle, xbe, yle, ybe;

		touchdiagbits++;
		/* clear + releitura imediata: se st2 continuar 0x80, o
		 * clear nao funcionou; se voltar 0x00, ele funcionou e o
		 * chip so' re-armou o buffer depois (toque continuo) */
		z = 0;
		regwrite(gt.addr, REGSTAT, &z, 1);
		st2 = touchdiagst();
		for(i = 0; i < POINTSZ; i++)
			q[i] = 0;
		if(regread(gt.addr, REGPTS, q, POINTSZ) < 0)
			q[0] = 0xff;
		st3 = touchdiagst();
		xle = p[1] | p[2]<<8;
		xbe = (p[1]<<8) | p[2];
		yle = p[3] | p[4]<<8;
		ybe = (p[3]<<8) | p[4];
		if(n > 0){
			touchdiagnev++;
			if(touchdiagnev <= 60)
				print("touch: diag EVENT t=%d cycle=%d phase=%d st=%2.2ux n=%d int=%d le=%d,%d be=%d,%d bytes=%2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux clear=%2.2ux/%2.2ux p2=%2.2ux %2.2ux %2.2ux %2.2ux\n",
					tick, touchcycle, touchphase, st, n,
					i2cpinread(PINT), xle, yle, xbe, ybe,
					p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
					st2, st3, q[0], q[1], q[2], q[3]);
			touchdiagseen = 1;
			/* injeta o ponto 0 para o wm marcar */
			touchmap(xle, yle, touchmode, &px, &py);
			touchscreen(px, py, &sx, &sy);
			touchb = 1;
			touchx = sx;
			touchy = sy;
			mousetrack(1, sx, sy, 0);
		}else{
			if(touchdiagbits <= 20 || touchdiagbits % 100 == 0)
				print("touch: diag RELEASE t=%d cycle=%d phase=%d st=%2.2ux int=%d clear=%2.2ux\n",
					tick, touchcycle, touchphase, st,
					i2cpinread(PINT), st2);
			touchdiagrel = 1;
			if(touchb){
				touchb = 0;
				mousetrack(0, touchx, touchy, 0);
			}
		}
	}
	/* resumo periodico: mostra st/int/p mesmo sem report */
	if(tick % 40 == 0)
		print("touch: diag t=%d cycle=%d phase=%d int=%d st=%2.2ux n=%d p=%2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux xy=%d,%d ev=%d bits=%d req=%2.2ux\n",
			tick, touchcycle, touchphase, i2cpinread(PINT), st, n,
			p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
			xi, yi, touchdiagnev, touchdiagbits, gtread1(0x8043));
	return 0;
}

/*
 * Fases do teste de baseline.  A ideia: se o dedo estiver no painel na
 * hora do power-on/reset, o GT911 calibra a baseline COM o dedo e o
 * toque seguinte nao tem delta.  Entao:
 *
 *   fase 0 (~100 polls): NAO TOCAR -- baseline limpa, config de OTP;
 *   fase 1 (~400 polls): PODE TOCAR (tap/arraste) -- a hora da verdade;
 *   fase 2 (~100): threshold 20/10 sem power-cycle;
 *   fase 3 (~100): threshold 1/1 (noise check).
 *
 * Sem power-cycle entre as fases (um power-cycle recalibraria a baseline
 * e poderia mascarar o dedo de novo).
 */
static void
touchdiagphase(int n)
{
	static char *names[] = {
		"DO NOT TOUCH (clean baseline, OTP 80/60)",
		"TOUCH NOW (OTP 80/60)",
		"lvl=20/10 (no power-cycle)",
		"lvl=1/1 (noise check)",
	};

	if(n < 0 || n >= (int)nelem(names))
		return;
	print("touch: === cycle %d phase %d: %s (cmd=%d esd=%d stat=%d st=%d int=%d)\n",
		touchcycle, n, names[n], gtread1(0x8040), gtread1(0x8041),
		gtread1(0x8044), touchdiagst(), i2cpinread(PINT));
	switch(n){
	case 0:
		/* baseline calibrada no boot sem dedo; atende pedido de FW */
		touchhandlefwreq();
		break;
	case 1:
		print("touch: >>> FROM NOW ON YOU CAN TOUCH (tap in several places)\n");
		break;
	case 2:
		cfgvariant(15, 20, 10, "lvl20");
		break;
	case 3:
		cfgvariant(15, 1, 1, "lvl1");
		break;
	}
	touchdiagclear();
}

#endif

/*
 * Um ciclo de polling: status, ponto 0, limpa o buffer e injeta no
 * device de ponteiro.  Devolve -1 so' em erro de I2C.
 *
 * Duas mudancas do round 77, no caminho que perdia o release:
 *
 * 1. o status e' relido ANTES do clear.  Antes o codigo lia o status,
 *    lia o ponto e limpava: se o dedo levantasse entre a leitura do
 *    status e o clear, o chip atualizava o buffer para o release
 *    (n=0) e o clear apagava esse release sem ninguem ler.  O `touchb'
 *    ficava 1 para sempre e a Mesa esperava o up para sempre.
 * 2. se a releitura ve um release (0x80, n=0) enquanto o ponto estava
 *    sendo lido, o ponto e' DESCARTADO (pode ser obsoleto) e o buffer
 *    NAO e' liberado: o poll seguinte entrega o release.  Um tap que
 *    caia nessa janela de ~1 ms se perde, mas nunca chega um down com
 *    coordenada velha nem um up some.
 */
static int
touchpoll(void)
{
	uchar p[POINTSZ], st, st2, z;
	int n, r, rawx, rawy, px, py, sx, sy, b;

	/*
	 * Porta de entrada barata: so' o status (1 byte, ~0,5 ms no
	 * bit-bang).  A maioria dos polls nao tem nada e nao paga o ponto.
	 */
	if((r = regread(gt.addr, REGSTAT, &st, 1)) < 0)
		return r;
	if((st & 0x80) == 0)
		return 0;		/* nada novo */
	n = st & 0x0f;
	if(n > NPOINT)
		n = NPOINT;
	if(n > 1 && touchmulti++ < 5)
		print("touch: report with %d points (using point 0)\n", n);
	b = 0;
	rawx = rawy = 0;
	if(n > 0){
		/* 0x814F: ponto 0 (id, xl, xh, yl, yh, size...) */
		if((r = regread(gt.addr, REGPTS, p, POINTSZ)) < 0)
			return r;
		rawx = p[1] | p[2]<<8;
		rawy = p[3] | p[4]<<8;
		b = 1;
	}
	touchreport();
	if((r = regread(gt.addr, REGSTAT, &st2, 1)) < 0)
		return r;
	if(b && (st2 & 0x80) && (st2 & 0x0f) == 0)
		return 0;		/* release chegou: descarta o ponto, nao limpa */
	if(b && touchinwake && !touchb){
		/* the wake pulse's echo of an old point: not a press */
		z = 0;
		if((r = regwrite(gt.addr, REGSTAT, &z, 1)) < 0)
			return r;
		if(++touchechoes <= 3 || touchechoes % 100 == 0)
			print("touch: wake echo dropped #%lud raw=(%d,%d)\n",
				touchechoes, rawx, rawy);
#ifdef FAULTTEST
		touchechoed = 1;
#endif
		return 0;
	}
	/* buffer liberado: 0 no status (senao nao ha' novo report) */
	z = 0;
	if((r = regwrite(gt.addr, REGSTAT, &z, 1)) < 0)
		return r;

#ifdef FAULTTEST
	/*
	 * A tap shorter than the wake is dropped whole.  The tests in QEMU
	 * (scripts/clocktest-qemu.py) tap again only after this line, so it
	 * comes every time, unlike the one above.
	 */
	if(b == 0 && touchb == 0 && touchechoed)
		print("touch: released in the wake, no press\n");
	touchechoed = 0;
#endif
	if(b == 0){
		if(touchb == 0)
			return 0;
		touchb = 0;
		touchups++;
		mousetrack(0, touchx, touchy, 0);
		if(touchups <= NLOG || touchups % 100 == 0)
			print("touch: up #%d x=%d y=%d\n", touchups, touchx, touchy);
		return 0;
	}

	touchmap(rawx, rawy, touchmode, &px, &py);
	touchscreen(px, py, &sx, &sy);
	touchb = 1;
	touchx = sx;
	touchy = sy;
	touchwakecnt = 0;	/* toque de verdade: zera o auto-rearme */
	mousetrack(1, sx, sy, 0);
	touchdowns++;
	touchnev++;
	if(touchnev <= NLOG){
		int x0, y0, xs, ys, s0x, s0y, s1x, s1y;

		/* as duas hipoteses provaveis, para calibrar no silicio */
		touchmap(rawx, rawy, TMIDENT, &x0, &y0);
		touchscreen(x0, y0, &s0x, &s0y);
		touchmap(rawx, rawy, TMSWAP180, &xs, &ys);
		touchscreen(xs, ys, &s1x, &s1y);
		print("touch: raw=(%d,%d) max=%dx%d ident=%d,%d swap180=%d,%d screen=%d,%d b=%d\n",
			rawx, rawy, gt.xmax, gt.ymax, x0, y0, xs, ys, sx, sy, b);
	}
	if(touchdowns <= NLOG || touchdowns % 100 == 0)
		print("touch: down #%d x=%d y=%d\n", touchdowns, sx, sy);
	return 0;
}

/*
 * Wake do GT911 em ocioso (round 72, refeito no round 77).
 *
 * O config de OTP desta placa tem lowpwr=3: depois de alguns segundos
 * sem toque o chip entra em green mode (varredura lenta).  O datasheet
 * manda acordar pulsando o INT (o mesmo wake que o TOUCHDIAG usou e que
 * acordou o chip no silicio, §57.9): 3 ms dirigindo 1 e depois soltando.
 * O INT ocioso e' 1 (pull-up de 10K na placa); soltamos como entrada com
 * pull-up, nao flutuante.
 *
 * Depois do pulso o chip emite um report -- normalmente o release
 * pendente (st=0x80, n=0), as vezes o proprio toque.  Aqui ele e'
 * PROCESSADO (touchpoll), nao descartado: era o outro caminho que perdia
 * o up (o wake antigo lia e limpava sem injetar).  Devolve 0 ok, -1 I2C.
 */
static int
touchwake(char *why)
{
	int i, r;

	USED(why);
	i2cpinconf(PINT, 0, 0);		/* INT como saida */
	i2cpinset(PINT, 1);
	delay(3);
	i2cpinconf(PINT, 1, 1);		/* solta: entrada com pull-up */
	delay(5);
	r = 0;
	touchinwake = 1;
	for(i = 0; i < 3; i++){
		if(touchpoll() < 0){	/* erro de I2C */
			r = -1;
			break;
		}
		delay(5);
	}
	touchinwake = 0;
	return r;
}

/*
 * Rearme do chip.  Repete o caminho do "echo touch > /dev/i2cctl"
 * (i2crevive + touchinit): ciclo de EN + reset + config de OTP.  Se
 * falhar, touchok fica 0 e o kproc dorme (o console ainda pode rearmar).
 *
 * Round 82: com o rearme acontecendo a cada ~30 s em repouso, as 4 linhas
 * do probe (pinos/barramento/produto/pronto) custavam ~1,3 s de Dis por
 * rearme.  Durante o rearme o probe fica QUIETO -- o "rearmando" e o
 * "rearme ok/falhou" continuam contando o que aconteceu.
 */
/* the finger the wm believes is down would stay down for good */
static void
touchlift(void)
{
	if(touchb){
		touchb = 0;
		mousetrack(0, touchx, touchy, 0);
	}
}

static void
touchoff(void)
{
	touchok = 0;
	touchlift();
}

static void
touchrearm(char *why)
{
	touchlift();
	print("touch: rearming the GT911 (%s)\n", why);
	i2crevive(I2CTOUCH);
	touchquiet++;
	if(touchinit() < 0){
		touchquiet--;
		touchtries++;
		if(touchtries > 1 && (touchretryms *= 2) > RETRYMAX)
			touchretryms = RETRYMAX;
		if(!touchever && touchtries >= RETRYNEVER)
			print("touch: rearm failed (touchok=0; \"echo touch > /dev/i2cctl\")\n");
		else
			print("touch: rearm failed (touchok=0); trying again in %d s\n",
				touchretryms/1000);
		return;
	}
	touchquiet--;
	touchtries = 0;
	touchretryms = RETRYMIN;
	print("touch: rearme ok (0x%.2ux)\n", gt.addr);
	touchwakecnt = 0;
	touchlastwake = touchnow();
}

/*
 * Down sem up (round 77): o GT911 parou de reportar no meio do gesto (ou o
 * release se perdeu).  A Mesa fica esperando o release e nao reage a mais
 * nada -- foi o sintoma do silicio.  Tenta primeiro o wake (que costuma
 * gerar o release); se nao vier, sintetiza o up (a Mesa volta na hora) e
 * rearma o chip.  Tudo em <= 2 s depois do ultimo report.
 */
static void
touchstuckrelease(char *why)
{
	if(!touchb)
		return;
	print("touch: down without up for %d ms (%s); synthetic release #%d + rearm\n",
		touchage()/1000, why, touchstuck + 1);
	touchstuck++;
	touchb = 0;
	mousetrack(0, touchx, touchy, 0);
	touchrearm("down without up");
}

/*
 * Processo do touch.  Sem interrupcao de timer o ritmo e' delay(2) +
 * sched().  Um poll POR VOLTA (round 77): o `i < 10' antigo fazia 10
 * rodadas de escalonamento por poll e, com ~10 kprocs, o poll caia para
 * ~5,6 por segundo no silicio -- 180 ms entre amostras, tempo de sobra
 * para um tap inteiro caber entre duas leituras.  Com 1 poll por volta o
 * round-robin (~2 ms x kprocs) e' o proprio intervalo, ~20-40 ms.
 */
void
touchkproc(void *arg)
{
	int i, err, r, ntmo;
#ifdef TOUCHDIAG
	int tick;
#endif

	USED(arg);
	i = 0;
	err = 0;
	r = 0;
	ntmo = 0;
#ifdef TOUCHDIAG
	tick = 0;
	touchphase = 0;
	touchphasetick = 0;
	touchdiagphase(0);
#endif
	for(;;){
		/* light sleep (touchsuspend): keep away from the chip */
		if(touchparked){
			tsleep(&up->sleep, return0, nil, 10);
			continue;
		}
		if(touchrearmdue){
			touchrearmdue = 0;
			touchrearm(touchwhy != nil ? touchwhy : "after sleep");
			touchwhy = nil;
			err = 0;
			ntmo = 0;
			continue;
		}
		if(!touchok){
			/* desligado: dorme ate' um revive ou a proxima tentativa */
			if(!touchever && touchtries >= RETRYNEVER)
				sleep(&touchrdv, touchasked, nil);
			else{
				tsleep(&touchrdv, touchasked, nil, touchretryms);
				if(!touchrearmdue && !touchparked){
					touchrearm("retry");
					if(touchok)
						touchback++;
				}
			}
			err = 0;
			ntmo = 0;
			i = 0;
			continue;
		}
		/* a clock tick (10 ms) of real sleep: the old delay(2) was
		 * busy and the round-robin of busy pollers starved the VM */
		tsleep(&up->sleep, return0, nil, 10);
#ifdef TOUCHDIAG
		if(++i < 1)		/* poll a cada volta: ~delay(2) + I2C */
#else
		if(++i < 1)		/* 1 poll por volta (ver o comentario) */
#endif
			continue;
		i = 0;
#ifdef TOUCHDIAG
		tick++;
		r = touchdiagpoll(tick);
		if(r < 0){
#else
		r = touchpoll();
		if(r < 0){
#endif
			if(++err <= 5 || err % 100 == 0)
				print("touch: I2C failed (%d)%s\n", err,
					r == I2CTMO ? " (timeout)" : "");
			/*
			 * Timeout nao e' ruido: o escravo segurou o clock ou o
			 * barramento esta' preso.  O i2c.c ja' abortou a
			 * transacao e desativou o endereco; aqui o touch e'
			 * desligado depois de 3 seguidos (melhor perder o
			 * touch que travar o sistema) e o kproc dorme.  As 50
			 * falhas de NACK continuam valendo para o caso de o
			 * chip sumir do barramento sem timeout.
			 */
			if(r == I2CTMO)
				ntmo++;
			else
				ntmo = 0;
			if(ntmo >= NTMOFAIL){
				print("touch: %d timeouts in a row; touchok=0 (\"echo touch > /dev/i2cctl\" rearms it)\n", ntmo);
				touchoff();
				continue;
			}
			if(err >= 50){
				/* NAO pode dar return: kproctramp termina em `j 1b`
				 * e o Proc gira para sempre com a CPU. */
				print("touch: GT911 stopped answering; touchok=0 (revive in /dev/i2cctl)\n");
				touchoff();
				continue;
			}
			/* uma falha isolada de protocolo pode ser ruido */
			if(r != I2CTMO)
				busreset();
		}else{
			err = 0;
			ntmo = 0;
			beattouch(2);	/* poll do GT911 ok (instrumentacao) */
#ifndef TOUCHDIAG
			/*
			 * Watchdog do gesto (round 77).  O `touchb' so' volta a
			 * 0 com um report n=0 do GT911.  Se o up se perde (a
			 * corrida do status/clear, o chip travando no green
			 * mode), a Mesa fica presa no meio do gesto e nunca
			 * mais responde -- foi o sintoma do silicio.  Aqui o
			 * up e' recuperado em <= STUCKMS: primeiro com um wake
			 * (o chip costuma emitir o release pendente); se ele
			 * nao vier, release sintetico + rearme.
			 */
			if(touchb && touchage() >= STUCKMS*1000){
				if(touchwakeon){
					if(touchwake("stuck") < 0)
						print("touch: recovery wake failed on I2C\n");
				}
				if(touchb)	/* o wake nao entregou o release */
					touchstuckrelease("watchdog");
			}
			/*
			 * Wake em ocioso: 5 s sem NENHUM report e 5 s desde o
			 * ultimo pulso.  Conta os wakes sem toque; a cada
			 * WAKERETRY (~30 s) rearma o chip inteiro (o caminho
			 * do "echo touch > /dev/i2cctl").  Desligado no
			 * TOUCHDIAG (o roteiro mexe no chip de proposito) e
			 * pelo knob "touchwake off".
			 */
			else if(touchwakeon && !touchb && touchage() >= (ulong)touchwakems*1000 &&
			    touchwakeage() >= (ulong)touchwakems*1000){
				touchlastwake = touchnow();
				touchwakecnt++;
				r = touchwake("idle");
				/* round 82: eram os 6 primeiros wakes (6 prints =
				 * ~2 s de Dis logo depois do primeiro frame) */
				if(touchwakecnt <= 2 || touchwakecnt % 60 == 0)
					print("touch: wake#%d (%d s without a report) int=%d ok=%d rep=%d%s\n",
						touchwakecnt, touchwakems/1000,
						i2cpinread(PINT), r, touchreportseq,
						touchwakeon ? "" : " (wake off)");
				/*
				 * The idle threshold expired and the wake that
				 * followed could not read the GT911 (I2C timeout):
				 * name it with the time the chip went unheard.  The
				 * i2c layer already logs the bus phase/duration.
				 */
				if(r < 0)
					timeoutlog("touchwake", (ulong)touchwakems*1000, ++touchwaketmo);
				/*
				 * By time, not by count: WAKERETRY wakes of
				 * WAKEIDLEMS (~2 min) without a touch.  Counting
				 * wakes made the rearm (EN + reset, ~1.4 s with
				 * the touch dead) come every ~25 s with a 1 s
				 * wake interval.
				 */
				if((ulong)touchwakecnt*touchwakems >= (ulong)WAKERETRY*WAKEIDLEMS && touchok){
					touchwakecnt = 0;
					touchrearm("auto: no touch");
				}
			}
#endif
		}
#ifdef TOUCHDIAG
		if(++touchphasetick >= phasedly(touchphase)){
			touchphasetick = 0;
			touchphase++;
			if(touchphase >= NPHASE){
				touchphase = 0;
				touchcycle++;
			}
			touchdiagphase(touchphase);
		}
#endif
	}
}

/*
 * Restaura o config original do painel (touchlvl=80, leavelvl=60,
 * lowpwr=3 -- os valores lidos antes de qualquer escrita).  As escritas
 * com Config_Fresh=1 ficam gravadas no chip (sobrevivem a power-cycle);
 * se alguma rodada de diagnostico mudou esses campos, o boot normal
 * conserta antes de usar o touch.
 */
static void
touchrestorecfg(void)
{
	uchar c[186];
	int i, sum;

	if(regread(gt.addr, 0x8047, c, sizeof c) < 0)
		return;
	if(c[12] == 80 && c[13] == 60 && (c[14] & 0x0f) == 3)
		return;
	print("touch: panel config changed (lvl %d/%d lowpwr %d); restoring 80/60/3\n",
		c[12], c[13], c[14] & 0x0f);
	c[12] = 80;
	c[13] = 60;
	c[14] = (c[14] & 0xf0) | 3;
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	c[184] = ((~sum) + 1) & 0xff;
	c[185] = 1;
	if(regwrite(gt.addr, 0x8047, c, sizeof c) == 0){
		delay(20);
		print("touch: config restored (chk=%2.2ux)\n", c[184]);
	}
}

/*
 * Acha o endereco do GT911.  Tres hipoteses, nesta ordem:
 *
 *   1. INT baixo no reset -> 0x5D (o normal nesta placa), a ~160 kHz;
 *   2. INT alto no reset  -> 0x14, idem;
 *   3. sem dirigir o INT (pull-up, strapping da placa) -> tenta os dois.
 *
 * Se as duas primeiras falharem, repete tudo a ~40 kHz: se o barramento
 * estiver marginal (pull-up fraco, fio comprido), a primeira passada
 * perde o ACK mas a lenta passa.  Cada reset custa ~180 ms; numa placa
 * boa so' a primeira tentativa roda.
 */
static int
touchfind(void)
{
	int pass;

	for(pass = 0; pass < 3; pass++){
		/* cada passada tem tentativas de verdade: se a anterior gastou
		 * os 3 timeouts do endereco, o chip ficaria "desativado" e as
		 * passadas lentas/strapping nao rodariam */
		i2crevive(I2CBUS);
		i2cslow(I2CBUS, pass == 0 ? I2CDELAY : I2CDELAY_SLOW);
		if(pass < 2){
			/* INT dirigido: baixo escolhe 0x5D, alto escolhe 0x14 */
			gtreset(0);
			if(gtprobe(A5D) == 0)
				return 0;
			gtreset(1);
			if(gtprobe(A14) == 0)
				return 0;
		}else{
			/* INT solto: vale o strapping da placa */
			i2cpinconf(PINT, 1, 1);
			i2cpinset(PRST, 0);
			delay(RSTMS);
			i2cpinset(PRST, 1);
			delay(BOOTMS + RELEASEMS);
			if(gtprobe(A5D) == 0 || gtprobe(A14) == 0)
				return 0;
		}
		if(pass == 0)
			print("touch: retrying I2C at %d us per edge\n", I2CDELAY_SLOW);
		else if(pass == 1)
			print("touch: retrying with INT floating (strapping)\n");
	}
	return -1;
}

/*
 * Chamado uma vez no boot (kdemoproc), antes do disinit.  Devolve 0 se
 * o GT911 respondeu com o product ID "911"; nesse caso o main.c cria o
 * kproc.  Qualquer falha aqui e' limpa: `touchok` fica 0 e o resto do
 * boot nao depende disto (o QEMU nao emula o GT911, entao la' o log
 * mostra o probe falhando e nada mais).
 */
int
touchinit(void)
{
	uchar max[4];

	touchok = 0;
	touchb = 0;
	touchnev = 0;
	touchreportseq = 0;
	touchwakecnt = 0;
	touchlastus = touchnow();
	touchlastwake = touchlastus;

	/* tabela de enderecos desativados do i2c limpa: um timeout de uma
	 * tentativa anterior nao pode fazer a proxima ser pulada */
	i2crevive(I2CTOUCH);

	/* trilho do touch (ativo alto): um ciclo de power-on garante que o
	 * GT911 saia de um sleep eventual deixado pelo firmware anterior */
	i2cpinconf(PEN, 0, 0);
	i2cpinset(PEN, 0);
	delay(20);
	i2cpinset(PEN, 1);
	delay(PWRMS);
	i2cpinconf(PRST, 0, 0);
	i2cpinset(PRST, 1);
	i2cpinconf(PINT, 1, 1);
	i2cpinconf(PSCL, 1, 1);
	i2cpinconf(PSDA, 1, 1);
	i2cpinset(PSCL, 1);
	i2cpinset(PSDA, 1);
	delay(PWRMS);

	if(touchquiet == 0){
		print("touch: pins scl=%d sda=%d int=%d rst=%d en=%d\n",
			PSCL, PSDA, PINT, PRST, PEN);
		print("touch: bus idle scl=%d sda=%d\n", i2cpinread(PSCL), i2cpinread(PSDA));
	}
	busreset();

	if(touchfind() < 0){
		print("touch: GT911 did not answer at 0x5D or 0x14 (not even slowly); going on without touch\n");
		return -1;
	}

	/* limites configurados no controlador (0x8048) */
	gt.xmax = 0;
	gt.ymax = 0;
	if(regread(gt.addr, REGMAX, max, 4) == 0){
		gt.xmax = max[0] | max[1]<<8;
		gt.ymax = max[2] | max[3]<<8;
	}
	if(gt.xmax <= 0 || gt.ymax <= 0){
		gt.xmax = 480;
		gt.ymax = 800;
		print("touch: 0x8048 did not come; assuming portrait 480x800\n");
	}
	/* sensor deitado (retrato) = o caso desta placa */
	if(gt.ymax > gt.xmax)
		touchmode = TMSWAP180;
	else
		touchmode = TMIDENT;

#ifdef TOUCHDIAG
	print("touch: diag status before clear=%d\n", touchdiagst());
#endif
	touchrestorecfg();

	/* limpa um report pendente para o primeiro toque chegar limpo */
	max[0] = 0;
	regwrite(gt.addr, REGSTAT, max, 1);

	touchok = 1;
	touchever = 1;
	if(touchquiet == 0)
		print("touch: GT911 0x%.2ux ready, raw %dx%d, map %d\n",
			gt.addr, gt.xmax, gt.ymax, touchmode);
#ifdef TOUCHDIAG
	touchdiagrestore();
	touchdiagcfg();
	touchdiagcfg2();
	touchhandlefwreq();
	if(regread(gt.addr, 0x8047, cfgorig, sizeof cfgorig) == 0){
		cfgorigok = 1;
		print("touch: snapshot of the original config (186 B) for the phases\n");
	}
	print("touch: diag init int=%d st=%d cmd=%d esd=%d stat=%d\n",
		i2cpinread(PINT), touchdiagst(), gtread1(0x8040), gtread1(0x8041),
		gtread1(0x8044));
	/* comando 0 = "read coordinates status"; o exemplo da Seeed escreve
	 * 0 em 0x8040 depois do probe -- veja se muda algo */
	{
		uchar z = 0;
		regwrite(gt.addr, 0x8040, &z, 1);
	}
	delay(10);
	print("touch: diag after cmd0 int=%d st=%d\n", i2cpinread(PINT), touchdiagst());
	touchdiagwake("init");
#endif
	return 0;
}

/*
 * Rearma o GT911 a pedido ("echo touch > /dev/i2cctl", devsensors.c).
 * Quem refaz o probe (ciclo de EN + reset por INT + product ID) e' o
 * kproc, que esta' dormindo em touchrdv: feito aqui, brigaria com a
 * tentativa que o proprio kproc faz de tempos em tempos (EN/RST fora do
 * lock do barramento).  So' age com o touch desligado.
 */
void
touchrevive(void)
{
	if(touchok){
		print("touch: revive ignored (already ok)\n");
		return;
	}
	touchtries = 0;
	touchretryms = RETRYMIN;
	touchwhy = "on request";
	touchrearmdue = 1;
	wakeup(&touchrdv);
}

/*
 * "echo touchwake [on|off] > /dev/i2cctl":
 *   sem argumento: aplica o wake agora (diagnostico);
 *   on|off:        liga/desliga o wake AUTOMATICO sem parar o polling
 *                  (knob do round 77 para separar "o wake atrapalha o
 *                  report" de "o chip dorme sozinho").
 */
void
touchwakecmd(void)
{
	uchar st;
	int before;

	if(!touchok){
		print("touch: wake ignored (touchok=0; use \"echo touch > /dev/i2cctl\")\n");
		return;
	}
	st = 0xff;
	before = touchreportseq;
	regread(gt.addr, REGSTAT, &st, 1);
	print("touch: wake on request (int=%d st=%2.2ux wakeauto=%d)\n",
		i2cpinread(PINT), st, touchwakeon);
	if(touchwake("cmd") < 0)
		print("touch: wake status read failed\n");
	else
		print("touch: wake ok (int=%d reports+%d down=%d up=%d)\n",
			i2cpinread(PINT), touchreportseq - before, touchdowns, touchups);
}

/* "echo touchwake on|off > /dev/i2cctl" (o i2cctl chama com o valor) */
void
touchsetwake(int on)
{
	touchwakeon = on ? 1 : 0;
	print("touch: automatic wake %s\n", touchwakeon ? "on" : "off");
}

/*
 * "echo touchrearm > /dev/i2cctl": forca o rearme do GT911 mesmo com
 * touchok=1 (o "touch" so' age com o touch desligado).  Diagnostico.
 */
void
touchforcedrearm(void)
{
	/*
	 * Not touchrearm() here: it runs touchinit (touchok=0 meanwhile)
	 * outside the kproc, which then went to sleep on touchrdv and
	 * nobody woke it -- the touch stopped for good (sleep-r3).  The
	 * kproc does the rearm itself, as after a light sleep.
	 */
	touchwhy = "forced";
	touchrearmdue = 1;
	wakeup(&touchrdv);
}

/*
 * "echo touchstats > /dev/i2cctl": contadores do caminho do evento, para
 * o log do silicio mostrar onde o report para.
 */
void
touchstats(void)
{
	uchar st;

	st = 0;
	if(touchok)
		regread(gt.addr, REGSTAT, &st, 1);
	print("touch: stats ok=%d addr=0x%.2ux down=%d up=%d stuck=%d wake=%d "
		"wakeauto=%d reportseq=%d age=%dms b=%d last=%d,%d int=%d st=%2.2ux multi=%d "
		"tries=%d retry=%ds back=%d\n",
		touchok, gt.addr, touchdowns, touchups, touchstuck, touchwakecnt,
		touchwakeon, touchreportseq, touchage()/1000, touchb, touchx, touchy,
		i2cpinread(PINT), st, touchmulti,
		touchtries, touchok ? 0 : touchretryms/1000, touchback);
}

/*
 * "echo lowpwr N > /dev/i2cctl": troca o campo lowpwr do config (0..15)
 * e regrava o bloco com Config_Fresh=1.  Serve para testar no silicio
 * se o green mode e' o culpado pelo toque morrer em ocioso -- lowpwr=0
 * desliga a varredura lenta (gasta mais).  O touchrestorecfg() do boot
 * seguinte volta ao 3 de OTP, entao o teste nao gruda no chip.
 *
 * A escrita e' o mesmo bloco de 186 bytes (0x8047..0x8100) com o
 * checksum recalculado do cfgvariant()/TOUCHDIAG; aqui sem o ifdef
 * porque o comando existe no build normal tambem.
 */
int
touchlowpwr(int n)
{
	uchar c[186];
	int i, sum;

	if(!touchok){
		print("touch: lowpwr ignored (touchok=0)\n");
		return -1;
	}
	if(n < 0 || n > 15){
		print("touch: lowpwr outside 0..15 (%d)\n", n);
		return -1;
	}
	if(regread(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: lowpwr: cfg read failed\n");
		return -1;
	}
	c[14] = (c[14] & 0xf0) | (n & 0x0f);
	sum = 0;
	for(i = 0; i < 184; i++)
		sum += c[i];
	c[184] = ((~sum) + 1) & 0xff;
	c[185] = 1;
	if(regwrite(gt.addr, 0x8047, c, sizeof c) < 0){
		print("touch: lowpwr: cfg write failed\n");
		return -1;
	}
	delay(20);
	print("touch: lowpwr=%d written (chk=%2.2ux); the next boot restores 3 (OTP)\n",
		n, c[184]);
	return 0;
}

/*
 * Light sleep (sleep.c, through board.c).  The touch is NOT a wake
 * source: in a pocket the glass is touched all the time.  The GT911 gets
 * its sleep command (0x8040 = 5, with INT driven low first and kept low:
 * a high INT is the chip's wake signal), so it does not scan.  On the
 * way back the touch kproc rearms it (touchrearm: reset and init, the
 * path the idle recovery already uses), so whatever it saw before is
 * gone and no down is pending.
 */
enum {
	REGCMD		= 0x8040,
	CMDSLEEP	= 5,
};

void
touchsuspend(void)
{
	uchar c;

	touchparked = 1;
	touchslept = 0;
	if(!touchok)
		return;
	if(touchb){
		/* a finger on the glass right now: the wm must not keep it down */
		touchb = 0;
		mousetrack(0, touchx, touchy, 0);
	}
	i2cpinconf(PINT, 0, 0);
	i2cpinset(PINT, 0);
	delay(5);
	c = CMDSLEEP;
	if(regwrite(gt.addr, REGCMD, &c, 1) < 0){
		print("touch: GT911 sleep failed on I2C; rearm on wake\n");
		i2cpinconf(PINT, 1, 1);
		return;
	}
	touchslept = 1;
	touchsleptms = TK2MS(MACHP(0)->ticks);
}

void
touchresume(void)
{
	if(!touchok){
		touchparked = 0;
		return;
	}
	if(!touchslept){
		touchrearmdue = 1;
		touchparked = 0;
		return;
	}
	/*
	 * Waking the GT911 with the INT pulse of the datasheet left the
	 * touch dead on silicon (sleep-r3).  The kproc does the full
	 * rearm instead (reset with the INT address strap, as at boot):
	 * slower (~100 ms) but it does not depend on the chip's wake.
	 */
	i2cpinconf(PINT, 1, 1);
	touchrearmdue = 1;
	touchb = 0;
	touchwakecnt = 0;
	touchlastus = touchnow();
	touchlastwake = touchlastus;
	touchslept = 0;
	touchparked = 0;
}

/* touch events since boot: user input for the autosleep (sleep.c) */
ulong
touchinputs(void)
{
	return touchdowns + touchups;
}
