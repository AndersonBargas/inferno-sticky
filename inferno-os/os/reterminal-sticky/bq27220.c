/*
 * Fuel gauge BQ27220 (TI) no barramento dos sensores do reTerminal
 * Sticky: I2C0, SCL=GPIO0 SDA=GPIO1, endereco 0x55.
 *
 * O chip usa "standard commands" de 1 byte: escreve-se o codigo do
 * comando e leem-se 2 bytes little-endian.  O i2c.c deste port ja' faz
 * exatamente esse ciclo (START, addr+W, comando, START repetido,
 * addr+R, 2 bytes, STOP) com teto de tempo e sem lock segurado, entao o
 * driver e' uma tabela de comandos e a conta de unidade.
 *
 * Mapa (TI SLUUBD4A, secao 2.2; conferido com o bq27220_reg.h do
 * Flipper e com o driver bq27220 do ESPHome):
 *
 *   0x00 CONTROL                  (subcomandos de 2 bytes; nao usamos)
 *   0x06 TEMPERATURE              0,1 K
 *   0x08 VOLTAGE                  mV
 *   0x0A BATTERY_STATUS           flags (ver abaixo)
 *   0x0C CURRENT                  mA, int16 COM SINAL (+ = carga)
 *   0x10 REMAINING_CAPACITY       mAh
 *   0x12 FULL_CHARGE_CAPACITY     mAh
 *   0x2C STATE_OF_CHARGE          %
 *   0x2E STATE_OF_HEALTH          %
 *   0x3C DESIGN_CAPACITY          mAh
 *
 * BATTERY_STATUS (low byte primeiro):
 *   bit 0 DSG, 1 SYSDWN, 2 TDA, 3 BATTPRES, 4 AUTH_GD, 5 OCVGD,
 *   6 TCA, 7 RSVD; bit 8 CHGINH, 9 FC, 10 OTD, 11 OTC, 12 SLEEP,
 *   13 OCVFAIL, 14 OCVCOMP, 15 FD.
 *
 * O BQ27220 **nao tem bit de "charging"**: o estado de carga e' inferido
 * do sinal da corrente (|i| > 20 mA) e, no repouso, dos bits FC/DSG.
 * Corrente positiva = entrando na bateria (carga), negativa =
 * descarga; isso e' a convencao do datasheet e a que o /dev/battery
 * mostra.
 *
 * ## Ausente / QEMU
 *
 * O QEMU nao emula o gauge e o barramento fica sem pull-up (scl=0),
 * entao a leitura devolve I2CTMO/I2CERR.  `bq27220init()` trata como
 * "ausente": `bqok=0`, uma linha no console e o boot segue.  O
 * `/dev/battery` (devsensors.c, #S) responde erro 9P ("battery
 * ausente").  Nada bloqueia: o i2c tem teto por transacao e, depois de 3
 * timeouts, o endereco e' desativado -- as leituras seguintes voltam na
 * hora (ate' o proximo retry/rescan).
 *
 * Uma leitura completa sao 8 transacoes (~3 ms a 100 kHz); cada arquivo
 * le o gauge na hora, sem kproc e sem cache.  Se o gauge estiver
 * presente mas devolver lixo (barramento com ruido), `bq27220read()`
 * devolve I2CDATA e nada e' inventado.
 *
 * ## Integracao nesta arvore (round 83)
 *
 * Veio do `esp32-sys` (onde o driver nasceu junto do /mnt/sys): aqui o
 * unico consumidor e' o `/dev/battery` do devsensors.c, e o formato
 * completo (`bq27220fullstr`) e' o que a ficha 09 "energia" da Mesa le
 * de uma vez -- tensao, corrente, %, capacidade, design, temperatura,
 * estado e flags numa linha so', chave=valor.  O `BQTEST=1` da Makefile
 * troca o I2C por valores plausiveis: serve para validar a ficha e o
 * /dev/battery no QEMU, onde o gauge nao existe, e NAO vai no silicio.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	BQADDR		= 0x55,

	REGTEMP		= 0x06,		/* 0,1 K */
	RSENSEX		= 10,		/* 100 mOhm sense / 10 mOhm default */
	REGVOLT		= 0x08,		/* mV */
	REGFLAGS	= 0x0a,
	REGCUR		= 0x0c,		/* mA com sinal */
	REGREMAIN	= 0x10,		/* mAh */
	REGFULL		= 0x12,		/* mAh */
	REGSOC		= 0x2c,		/* % */
	REGDESIGN	= 0x3c,		/* mAh */

	/* BATTERY_STATUS */
	FDSG		= 1<<0,
	FFC		= 1<<9,
	FSLEEP		= 1<<12,

	/* plausibilidade (bateria Li-ion de 1 celula do Sticky) */
	MINMV		= 2500,
	MAXMV		= 5000,
	MINTEMP10	= 1731,		/* -100,0 C */
	MAXTEMP10	= 3731,		/* +100,0 C */

	CHGMA		= 20,		/* |i| abaixo disto e' repouso */
	NTRY		= 4,		/* tentativas no probe do boot */
	RETRYMS		= 20,		/* entre tentativas: deixa o gauge acordar */
	CACHEMS		= 1000,		/* leituras completas: no maximo 1 por segundo */
	REPROBEMS	= 5000,		/* sem gauge: tenta de novo a cada 5 s */
};

int	bqok;				/* o gauge respondeu e faz sentido */

/*
 * Last STATE_OF_CHARGE read (percent, -1 = unknown).  It is a cache, not a
 * second I2C path: every bq27220read() updates it, and bqbeat() reads
 * the gauge once a minute, so it is never older than that.  The epd low-battery guard (BATGUARD) reads this cache
 * and therefore never touches I2C on the refresh/UI path.
 */
int	bqpct = -1;

/* Le um comando padrao de 2 bytes little-endian. */
static int
bqread16(int reg, int *v)
{
	uchar b[2];
	int r;

	if((r = i2cread(I2CSENS, BQADDR, reg, 1, b, sizeof b)) < 0)
		return r;
	*v = b[0] | b[1]<<8;
	return 0;
}

/*
 * Le tudo o que o /dev/battery e o /mnt/sys precisam.  Devolve 0 ou o
 * codigo do i2c (I2CERR/I2CTMO) ou I2CDATA se os valores nao fizerem
 * sentido -- o chamador escolhe a mensagem.
 *
 * BQTEST=1 (build de diagnostico, nao vai no silicio) troca a leitura do
 * I2C por um valor plausivel fixo; serve para validar no QEMU o formato
 * do /dev/battery, a inferencia de carga e o /mnt/sys/status sem o chip.
 */
#ifdef BQTEST
static int	bqtestv[3] = {
	4120,
	/*
	 * BQTEST=1 is the original 78% probe; BQTEST=<n> (2..100) simulates
	 * that charge, which is what the low-battery guard test uses
	 * (BQTEST=12 BATGUARD=1) without the gauge.
	 */
	BQTEST > 1 && BQTEST <= 100 ? BQTEST : 78,
	-120,
};

/* battest mV pct mA (/dev/i2cctl): what the gauge says from now on */
void
bqtestset(char *s)
{
	int i;

	for(i = 0; i < nelem(bqtestv); i++)
		bqtestv[i] = strtol(s, &s, 0);
}

static int
bqtestread(Bq27220 *b)
{
	b->mv = bqtestv[0];
	b->tempc10 = 254;		/* 25,4 C */
	b->ma = bqtestv[2];
	b->pct = bqtestv[1];
	b->remmah = 1234;
	b->fullmah = 1500;
	b->designmah = 1500;
	b->flags = b->ma < 0 ? FDSG : 0;
	b->charge = bqchargestr(b);
	bqpct = b->pct;
	return 0;
}
#endif

/*
 * TI (SLUUBD4A 6.3): read-only standard commands need no wait, but the
 * host should not issue them more than twice per second, or the gauge
 * can reset on its watchdog.  A full read is 8 commands, and the
 * /dev/battery readers (the console's status line, Mesa's energy card)
 * poll it; the last good read is reused for CACHEMS.
 */
static Bq27220	bqlast;
static ulong	bqlastms;
static int	bqlastok;

static ulong
bqnow(void)
{
	return TK2MS(MACHP(0)->ticks);
}

static int bq27220read0(Bq27220*);

/*
 * The last good read if it is younger than maxms (0), else -1: the
 * battery stream (devstreams.c) takes the minute's read bqbeat just
 * made instead of a second trip on the I2C bus.
 */
int
bq27220last(Bq27220 *b, ulong maxms)
{
	if(!bqlastok || bqnow() - bqlastms >= maxms)
		return -1;
	*b = bqlast;
	return 0;
}

int
bq27220read(Bq27220 *b)
{
	int r;

	if(b == nil)
		return I2CDATA;
	if(bqlastok && bqnow() - bqlastms < CACHEMS){
		*b = bqlast;
		return 0;
	}
	r = bq27220read0(b);
	if(r == 0){
		bqlast = *b;
		bqlastms = bqnow();
		bqlastok = 1;
	}
	return r;
}

static int
bq27220read0(Bq27220 *b)
{
	int v, t, cur, soc, rem, full, design, flags, r;

#ifdef BQTEST
	return bqtestread(b);
#else
#define	RD(reg, x)	if((r = bqread16(reg, &(x))) < 0) return r
	RD(REGVOLT, v);
	RD(REGTEMP, t);
	RD(REGCUR, cur);
	RD(REGFLAGS, flags);
	RD(REGSOC, soc);
	RD(REGREMAIN, rem);
	RD(REGFULL, full);
	RD(REGDESIGN, design);
#undef	RD

	/* A capacidade nao entra na validacao: um gauge recem-configurado
	 * pode devolver full=0 ate' aprender a bateria; tensao/SoC/temp
	 * ja' separam um chip ausente (0xffff/0) de um valor plausivel. */
	if(v < MINMV || v > MAXMV || t < MINTEMP10 || t > MAXTEMP10 || soc > 100)
		return I2CDATA;

	b->mv = v;
	b->tempc10 = t - 2731;		/* 0,1 K -> 0,1 C */
	/*
	 * The board's sense resistor is R46 = 100 mOhm (schematic 260609);
	 * the gauge's default calibration assumes 10 mOhm, so it reports
	 * 10x the real current (5812 mA while charging at ~580 mA; the
	 * BQ25616 is set for ~555 mA).  Scale it here.
	 */
	b->ma = (short)cur / RSENSEX;	/* int16 com sinal */
	b->pct = soc;
	/*
	 * Capacities carry the same factor: the cell is 750 mAh (Seeed's
	 * hardware overview) and the gauge is configured with 7500, so
	 * its percent comes out right while every mAh is 10x.
	 */
	b->remmah = rem / RSENSEX;
	b->fullmah = full / RSENSEX;
	b->designmah = design / RSENSEX;
	b->flags = flags;
	b->charge = bqchargestr(b);
	bqpct = b->pct;
	return 0;
#endif
}

/* + = carregando (convencao do BQ27220); ver o comentario do topo */
char*
bqchargestr(Bq27220 *b)
{
	if(b->ma > CHGMA)
		return "charging";
	if(b->ma < -CHGMA)
		return "discharging";
	if(b->flags & FFC)
		return "full";
	if(b->flags & FDSG)
		return "discharging";
	return "idle";
}

/*
 * Texto do /dev/battery, o formato curto documentado no §69:
 *
 *   voltage=4120mV percent=78 current=-120mA status=discharging
 */
/*
 * Sem gauge no boot: tenta de novo, no maximo a cada REPROBEMS, quando
 * alguem le o /dev/battery.  O gauge pode ter estado em SLEEP/ocupado no
 * probe, e antes so' um "rescan" manual o trazia de volta.
 */
static ulong	bqprobems;

static int
bqready(void)
{
	if(bqok)
		return 1;
	if(bqprobems != 0 && bqnow() - bqprobems < REPROBEMS)
		return 0;
	bqprobems = bqnow();
	if(bqprobems == 0)
		bqprobems = 1;
	return bq27220init() == 0;
}

char*
bq27220str(char *buf, int n)
{
	Bq27220 b;
	int r;

	if(!bqready())
		return nil;
	if((r = bq27220read(&b)) < 0){
		USED(r);
		return nil;
	}
	snprint(buf, n, "voltage=%dmV percent=%d%% current=%dmA status=%s\n",
		b.mv, b.pct, b.ma, b.charge);
	return buf;
}

/*
 * Texto "cru" do /mnt/sys/battery -- tudo o que o gauge entrega, no
 * mesmo estilo chave=valor (facil de parsear no shell/Limbo).
 */
char*
bq27220fullstr(char *buf, int n)
{
	Bq27220 b;
	int c, r;

	if(!bqready())
		return nil;
	if((r = bq27220read(&b)) < 0){
		USED(r);
		return nil;
	}
	c = b.tempc10;
	snprint(buf, n, "voltage=%dmV current=%dmA percent=%d%% capacity=%d/%dmAh "
		"design=%dmAh temp=%s%d.%dC status=%s flags=0x%.4ux\n",
		b.mv, b.ma, b.pct, b.remmah, b.fullmah, b.designmah,
		c < 0 ? "-" : "", (c < 0 ? -c : c)/10, (c < 0 ? -c : c)%10,
		b.charge, b.flags);
	return buf;
}

/*
 * Diagnostico de uma linha para o boot e para o rescan:
 *   "bq27220: BQ27220 0x55, 4120mV -120mA 78% 25,4C discharging"
 * Devolve 0 se o chip respondeu e os valores fazem sentido.
 */
int
bq27220init(void)
{
	Bq27220 b;
	char msg[160];		/* a linha completa do fullstr tem ~120 */
	int i, r;

	bqok = 0;
	for(i = 0; i < NTRY; i++){
		if((r = bq27220read(&b)) == 0)
			break;
		if(i == NTRY-1 || r != I2CERR && r != I2CTMO)
			continue;
		/*
		 * With no gauge this runs at every read of /dev/battery, once
		 * a minute: a delay() here kept the CPU, and a quick tap fell
		 * between two reads of the touch.
		 */
		if(up != nil)
			tsleep(&up->sleep, return0, nil, RETRYMS);
		else
			delay(RETRYMS);
	}
	if(i == NTRY){
		if(r == I2CTMO)
			print("bq27220: BQ27220 0x55 i2c timeout (going on without a battery)\n");
		else if(r == I2CERR)
			print("bq27220: BQ27220 0x55 no ACK (going on without a battery)\n");
		else
			print("bq27220: BQ27220 0x55 answered but the values make no sense (I2CDATA)\n");
		return r < 0 ? r : I2CDATA;
	}
	bqok = 1;
	bq27220fullstr(msg, sizeof msg);
	print("bq27220: %s", msg);
	return 0;
}

/*
 * Once a minute, from the beat (beathook): read the gauge in the kernel.
 *
 * Before this the gauge was read only when a program opened
 * /dev/battery -- the Mesa's contentproc used to, the vt ruler does every
 * 60 s while it is on screen, the wm does not -- so bqpct (the epd's
 * low-battery guard) could stay at the boot value for hours, and the
 * UART log had one battery line per boot: the night the Sticky ran out
 * (2026-12-18, 100% at boot, dead ~4 h later) left nothing to tell a
 * gauge that was wrong from a battery that was simply empty.
 *
 * Now every percent step, and at least one line every 10 min, goes to
 * the console:
 *
 *   bat: 63% 3871mV -182mA 472/750mAh discharging
 *
 * plus one warning when the charge crosses 15%, 5% and 2% going down
 * (or the voltage drops under 3400 mV while discharging, whatever the
 * percent says -- that is the gauge disagreeing with the cell).
 *
 * The same lines, with the uptime in minutes in front, are appended to
 * /data/batlog, because the console is the USB port: on battery, with
 * the cable out, nothing reads it, and the interesting part is right
 * before the cell dies.  A "boot" line marks each start, so after a
 * power loss `cat /data/batlog' shows where the last run stopped.
 * About 100 lines a discharge, 32 KB cap (then it starts over).
 *
 * A reading that looks critical (batcrit.c) is taken again after
 * BatCritMs, and the third in a row turns the device off (power.c).
 */
enum {
	BEATMS		= 60*1000,	/* one gauge read a minute */
	LOGMS		= 10*60*1000,	/* a line at least every 10 min */
	LOWMV		= 3400,
	BATLOGMAX	= 32*1024,
};

static ulong	bqbeatms;
static ulong	bqlogms;
static int	bqlogpct = -1;
static int	bqwarned = 101;		/* lowest threshold already announced */
static int	bqlowmv;
static int	bqcrit;			/* critical readings in a row */
static int	bqbooted;

/* console line, and the same line with the uptime into /data/batlog */
static void
batlog(ulong now, char *fmt, ...)
{
	char buf[128], *msg;
	va_list arg;
	int n;

	msg = buf + snprint(buf, sizeof buf, "t=%lud ", now/60000);
	va_start(arg, fmt);
	n = vseprint(msg, buf + sizeof buf, fmt, arg) - buf;
	va_end(arg);
	print("%s", msg);
	if(!bqbooted){
		bqbooted = 1;
		datalog("batlog", "boot\n", 5, BATLOGMAX);
	}
	datalog("batlog", buf, n, BATLOGMAX);
}

void
bqbeat(void)
{
	static int thresh[] = { 15, 5, 2 };
	Bq27220 b;
	ulong now;
	int i;

	if(!bqok)
		return;
	now = bqnow();
	if(bqbeatms != 0 && now - bqbeatms < (bqcrit > 0 ? BatCritMs : BEATMS))
		return;
	bqbeatms = now;
	if(bqbeatms == 0)
		bqbeatms = 1;
	if(bq27220read(&b) < 0)
		return;
	if(b.pct != bqlogpct || now - bqlogms >= LOGMS){
		batlog(now, "bat: %d%% %dmV %dmA %d/%dmAh %s\n",
			b.pct, b.mv, b.ma, b.remmah, b.fullmah, b.charge);
		bqlogpct = b.pct;
		bqlogms = now;
	}
	if(b.ma > CHGMA){
		/* charging again: re-arm the warnings */
		bqwarned = 101;
		bqlowmv = 0;
		bqcrit = batreading(&b);
		return;
	}
	for(i = 0; i < nelem(thresh); i++)
		if(b.pct <= thresh[i] && thresh[i] < bqwarned){
			batlog(now, "bat: ALERT charge at %d%% (%dmV)\n", b.pct, b.mv);
			bqwarned = thresh[i];
		}
	if(b.ma < -CHGMA && b.mv < LOWMV && !bqlowmv){
		batlog(now, "bat: ALERT %dmV with the gauge saying %d%%\n", b.mv, b.pct);
		bqlowmv = 1;
	}
	i = bqcrit;
	bqcrit = batreading(&b);
	if(bqcrit >= BatCritN && i < BatCritN)
		batlog(now, "bat: CRITICAL %d%% %dmV: powering off\n", b.pct, b.mv);
}
