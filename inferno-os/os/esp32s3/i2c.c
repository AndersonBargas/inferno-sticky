/*
 * Bit-banged I2C on the ESP32-S3 (emulated open drain), two buses.
 *
 * The kernel has neither an I2C driver nor interrupts, and the pattern
 * that already worked on silicon is the touch one (touch.c, §57.2): GPIO
 * as an emulated open drain, clock via microdelay() and bus recovery.
 * This file is that code generalised, so touch and sensors share the same
 * engine with a lock per bus.
 *
 * reTerminal Sticky buses (Seeed "Hardware Overview" and the solar_os
 * manifest, boards/manifests/seeed_reterminal_sticky.toml):
 *
 *   bus 0 "sensors"  SCL=GPIO0  SDA=GPIO1
 *     0x44 SHT40          temperature/humidity
 *     0x51 PCF8563        RTC
 *     0x55 BQ27220        fuel gauge (/dev/battery, bq27220.c)
 *     0x6A LSM6DS3TR-C    6-axis IMU (SA0=0; 0x6B if SA0=1)
 *
 *   bus 1 "touch"     SCL=GPIO2  SDA=GPIO3
 *     0x5D GT911          capacitive panel (0x14 at reset with INT high)
 *
 * They are two distinct physical buses -- the GT911 has its own pull-ups
 * (R73/R74) and the TP_3V3 rail switched by GPIO42; the sensors are on the
 * module's I2C0, with board pull-ups and always powered.  Even so, two
 * tasks can talk at the same time (the touch kproc and the shell reading
 * /dev/th), so each bus has its own QLock: a whole transaction is atomic.
 *
 * ## Hardening (§65): no wait without a cap
 *
 * Inferno's scheduler is **cooperative**: a kproc that spins without
 * calling sched() freezes the whole system (console, wm, touch).  The
 * original bit-bang had loops bounded by *iterations*, but with no time
 * cap, no yielding and no giving up on the slave -- a stuck bus (GT911
 * clock stretching, SDA held at 0 by noise, weak pull-up) could hold the
 * CPU for tens of ms per transaction, every 20 ms, forever.  Now:
 *
 *   1. **Budget per transaction**, in nominal microseconds (each
 *      microdelay(1) of the waits is worth 1 us; each edge is worth
 *      b->dly):
 *        TMOWAIT  = 4 ms of *wait* (SCL/SDA) per transaction;
 *        TMOTRANS = 60 ms of total time (clock included).
 *      On overflow: abort in the middle of the bit, return I2CTMO (-2),
 *      reset the bus (9 pulses + STOP) and count towards disabling the
 *      address.
 *   2. **sched() inside the wait** (every YIELDUS of waiting): a
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

enum {
	/* GPIO e IO_MUX: mesmos offsets do epd.c/touch.c */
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
	GIN		= 0x3C,	/* pinos 0..31 */
	GIN1		= 0x40,	/* pinos 32..48 */

	IOMUXBASE	= 0x60009000,
	IOMUXREG	= 4,
	IFUN_PD		= 1<<7,
	IFUN_PU		= 1<<8,
	IFUN_IE		= 1<<9,
	IFUN_DRV_S	= 10,
	IMCU_SEL_S	= 12,
	IFUNC_GPIO	= 1,

#ifdef CCOUNTDELAY
	/*
	 * With CCOUNTDELAY microdelay(1) is a real microsecond; before it was
	 * ~3.75 us, and that slower pace is the one the buses were validated
	 * at.  At the nominal rate the sensor bus (board pull-ups) took a NACK
	 * on about one transaction in three on silicon: /dev/th, /dev/rtc and
	 * /dev/imu failed with "sem resposta no i2c" after a clean boot probe.
	 * The sensor bus keeps the old real timing (~19 us per edge, ~750 us
	 * of clock stretching per bit); the touch bus has its own pull-ups,
	 * ran with 0 errors at the nominal rate and stays there.
	 */
	SCLWAIT		= 750,	/* tentativas por bit (750 us de clock stretching) */
	I2CDLY_SENS	= 19,	/* ~26 kHz, o ritmo validado antes do CCOUNT */
	I2CDLY_TOUCH	= 3,	/* o GT911 tem pull-ups proprios: 0 erros no ritmo real */
#else
	SCLWAIT		= 200,	/* tentativas por bit (~750 us reais de clock stretching) */
	I2CDLY_SENS	= 5,	/* ~100 kHz nominais (~19 us reais por flanco) */
	I2CDLY_TOUCH	= 3,	/* ~160 kHz nominais (o que o GT911 ja' usava) */
#endif

	/* tetos de tempo, em us nominais (1 unidade = microdelay(1)) */
	TMOWAIT		= 4000,	/* espera (SCL/SDA) por transacao: 4 ms */

	/*
	 * The BQ27220 fuel gauge (sensor bus, 0x55) stretches the clock for
	 * up to 4 ms inside a packet in its NORMAL and INITIALIZATION modes
	 * (TI SLUUBD4A 6.4), and needs t(BUF) >= 66 us of bus-free time
	 * between packets addressed to it (6.3).  With 750 us per bit and
	 * 4 ms per transaction the driver gave up in the middle of a legal
	 * stretch and sent a "STOP" while the gauge still held SCL: the gauge
	 * saw a broken packet and NACKed the next register byte.  On the
	 * Sticky the gauge held SCL for more than 6 ms after the register
	 * byte (earlier traces measured ~35 ms), so the sensor bus waits up
	 * to 60 ms per bit and 200 ms per transaction ("stretch N" in
	 * /dev/i2cctl changes the per-bit limit at run time); the other
	 * chips on it never stretch, so a dead address still fails fast
	 * enough (and the dead-address table keeps it from repeating).
	 */
	SCLWAIT_SENS	= 60000,	/* us por bit no barramento dos sensores */
	TMOWAIT_SENS	= 200000,	/* us de espera por transacao (sensores) */
	TMOTRANS_SENS	= 250000,	/* us no total por transacao (sensores) */
	TBUFUS		= 70,	/* t(BUF) entre pacotes no barramento dos sensores */
	TMOTRANS	= 60000,/* duracao total por transacao: 60 ms */
	YIELDUS		= 256,	/* sched() a cada ~0,25 ms de espera */
	RESETWAIT	= 4000,	/* orcamento da recuperacao do barramento */

	MAXTMO		= 3,	/* timeouts seguidos -> endereco desativado */
	NTMO		= 8,	/* tamanho da tabela de desativados */
	/*
	 * A disabled address is tried again after DEADMIN, then twice as
	 * long after each failure, up to DEADMAX.  By time, not by number of
	 * calls: a sensor read once a minute took four hours to be tried
	 * again (it was 1 in 256 calls), one read in a loop, seconds.
	 */
	DEADMIN		= 1000,		/* ms */
	DEADMAX		= 60000,
	NFLOG		= 3,	/* primeiros timeouts logados por endereco */
	TRACELOG	= 64,	/* depois, 1 em N */

	SCANLO		= 0x08,
	SCANHI		= 0x77,
	SCANMAX		= 400,	/* texto da varredura em i2cscanstr() */
};

/* fases da transacao (o log de timeout diz em qual travou) */
enum {
	PHIDLE,
	PHSTART,
	PHADDR,
	PHREG,
	PHDATA,
	PHSTOP,
};

static char *phasename[] = {
	"idle", "start", "address", "register", "data", "stop",
};

#define	W1TS(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))
#define	W1TC(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))

typedef struct Bus	Bus;
struct Bus
{
	int	scl;
	int	sda;
	int	dly;		/* microdelay por flanco */
	int	sclwait;	/* teto de clock stretching por bit (0 = SCLWAIT) */
	int	tmowait;	/* teto de espera por transacao (0 = TMOWAIT) */
	int	tmotrans;	/* teto total por transacao (0 = TMOTRANS) */
	ulong	tmostretch;	/* stretch no ultimo timeout, us (diagnostico) */
	int	tbuf;		/* pausa depois do STOP (bus-free time), us */
	int	nopullup;	/* SCL em 0 no i2cinit (QEMU): sem os tetos longos */
	ulong	maxstretch;	/* maior stretch visto num bit, us (diagnostico) */
	char	*name;
	QLock	lk;		/* uma transacao inteira e' atomica */
	int	stuck;		/* SCL nao subiu: sem pull-up (QEMU) */
	int	phase;		/* fase corrente (log de timeout) */
	int	addr;		/* endereco da transacao corrente */
#ifdef FAULTTEST
	int	fault;		/* what this transaction acts out (devfault.c) */
#endif

	/* orcamento da transacao corrente */
	ulong	vus;		/* tudo (espera + clock) */
	ulong	wus;		/* so' espera */
	ulong	yieldus;	/* marca do ultimo sched() */

	/* diagnostico acumulado */
	ulong	ntx;		/* transacoes */
	ulong	ntmo;		/* timeouts */
	ulong	nerr;		/* NACK/erro de protocolo */
	ulong	nskip;		/* chamadas que nem tentaram (endereco morto) */

	/* enderecos desativados */
	struct {
		int	addr;	/* 0 = vazio */
		int	fails;
		ulong	wait;	/* ms: the current backoff */
		ulong	next;	/* uptime, ms, of the next try */
	} dead[NTMO];

	/* the last failure and what came back (/dev/i2cctl) */
	int	lastaddr;	/* 0 = none so far */
	int	lastphase;
	int	lasterr;	/* I2CTMO or I2CERR */
	ulong	lastms;		/* uptime */
	ulong	nstuck;		/* times SDA was found low before a START */
	ulong	nback;		/* disabled addresses that answered again */

	/* limite do log por endereco */
	int	logaddr;
	int	nlog;
};

static Bus i2cbus[Ni2cbus] = {
	{ .scl = BOARD_I2C0_SCL, .sda = BOARD_I2C0_SDA, .dly = I2CDLY_SENS, .name = "sensors",
	  .sclwait = SCLWAIT_SENS, .tmowait = TMOWAIT_SENS, .tmotrans = TMOTRANS_SENS,
	  .tbuf = TBUFUS },
	{ .scl = BOARD_I2C1_SCL, .sda = BOARD_I2C1_SDA, .dly = I2CDLY_TOUCH, .name = "touch" },
};

static char scanbuf[SCANMAX];
static int nscan = -1;		/* -1 = nunca varreu */

/*
 * Pads.  Isto e' o acesso cru ao GPIO/IO_MUX e tambem serve ao buzzer
 * (GPIO48) e ao touch (EN/RST/INT); o i2c.c e' o dono desse acesso.
 */
void
i2cpinconf(int pin, int ie, int pu)
{
	volatile ulong *r;
	ulong v;

	/* pad como GPIO; ie=1 deixa a entrada ligada (necessario no SDA/SCL) */
	r = (volatile ulong*)(IOMUXBASE + IOMUXREG + 4*pin);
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
	if(pin < 32){
		if(ie)
			W1TC(GEN_W1TC, 1UL<<pin);
		else
			W1TS(GEN_W1TS, 1UL<<pin);
	}else{
		pin -= 32;
		if(ie)
			W1TC(GEN1_W1TC, 1UL<<pin);
		else
			W1TS(GEN1_W1TS, 1UL<<pin);
	}
}

void
i2cpinset(int pin, int v)
{
	if(pin < 32){
		if(v)
			W1TS(GOUT_W1TS, 1UL<<pin);
		else
			W1TC(GOUT_W1TC, 1UL<<pin);
	}else{
		pin -= 32;
		if(v)
			W1TS(GOUT1_W1TS, 1UL<<pin);
		else
			W1TC(GOUT1_W1TC, 1UL<<pin);
	}
}

int
i2cpinread(int pin)
{
	/* o S3 tem dois bancos: IN (0..31) e IN1 (32..48) */
	if(pin < 32)
		return (*(volatile ulong*)(GPIOBASE+GIN) >> pin) & 1;
	return (*(volatile ulong*)(GPIOBASE+GIN1) >> (pin-32)) & 1;
}

static void
sdaout(Bus *b, int v)
{
	if(v){
		/*
		 * Release = turn the output off; the pull-up raises the line.
		 * The latch stays at 0.  This used to set the latch to 1 FIRST,
		 * with the output still on: for a moment the pad drove the line
		 * high push-pull, against a slave holding it low (an ACK, or
		 * the BQ27220's clock stretch).  The gauge saw that glitch as an
		 * extra clock edge, lost the packet and then held SCL for
		 * hundreds of ms.
		 */
		i2cpinconf(b->sda, 1, 1);	/* entrada = solta */
	}else{
		i2cpinset(b->sda, 0);		/* latch em 0 antes de ligar a saida */
		i2cpinconf(b->sda, 0, 0);	/* saida */
	}
}

static void
sclout(Bus *b, int v)
{
	if(v){
		/* release only (see sdaout): never drive SCL high */
		i2cpinconf(b->scl, 1, 1);
	}else{
		i2cpinset(b->scl, 0);		/* idem: evita pulso alto contra o
						 * clock stretching do escravo */
		i2cpinconf(b->scl, 0, 0);
	}
}

/* um flanco: consome `dly` do orcamento total (nao e' espera) */
static void
i2cdelay(Bus *b)
{
	microdelay(b->dly);
	b->vus += b->dly;
}

static int
overbudget(Bus *b)
{
	if(b->wus > (b->tmowait && !b->nopullup ? b->tmowait : TMOWAIT) ||
	   b->vus > (b->tmotrans && !b->nopullup ? b->tmotrans : TMOTRANS)){
		b->stuck = 1;
		return 1;
	}
	return 0;
}

/* cede a CPU de tempos em tempos enquanto espera o escravo */
static void
maybeYield(Bus *b)
{
	if(b->wus - b->yieldus < YIELDUS)
		return;
	b->yieldus = b->wus;
	if(up != nil)
		sched();
}

/* SCL as the driver sees it: low while a FaultTimeout holds it */
static int
sclread(Bus *b)
{
#ifdef FAULTTEST
	if(b->fault == FaultTimeout)
		return 0;
#endif
	return i2cpinread(b->scl);
}

/*
 * Libera o SCL e espera ele subir de verdade: um escravo pode segurar o
 * clock (clock stretching).  Devolve 0 se subiu e -1 se estourou (uma
 * volta de SCLWAIT sem subir, ou o orcamento da transacao).  Nunca
 * espera sem teto e cede a CPU no meio -- e' esta funcao que impede um
 * escravo travado de congelar o kernel.
 */
static int
sclhigh(Bus *b)
{
	int i, n;

	sclout(b, 1);
	if(sclread(b))
		return 0;
	n = b->sclwait && !b->nopullup ? b->sclwait : SCLWAIT;
	for(i = 0; i < n; i++){
		microdelay(1);
		b->wus++;
		b->vus++;
		maybeYield(b);
		if(sclread(b)){
			if(i+1 > b->maxstretch)
				b->maxstretch = i+1;
			return 0;
		}
		if(overbudget(b)){
			b->tmostretch = i+1;
			return -1;
		}
	}
	b->tmostretch = n;
	b->stuck = 1;
	return -1;
}

/* "stretch N" do /dev/i2cctl: teto de clock stretching por bit, em us */
void
i2cstretch(int bi, int us)
{
	Bus *b;

	if(bi < 0 || bi >= Ni2cbus || us <= 0)
		return;
	b = &i2cbus[bi];
	qlock(&b->lk);
	b->sclwait = us;
	if(b->tmowait < 3*us)
		b->tmowait = 3*us;
	if(b->tmotrans < 4*us)
		b->tmotrans = 4*us;
	qunlock(&b->lk);
}

/*
 * Recupera um barramento preso: SDA baixo com SCL alto impede um START.
 * Nove pulsos de clock fazem qualquer escravo no meio de um byte soltar
 * o SDA; depois um STOP deixa o barramento ocioso.  Tem orcamento
 * proprio (RESETWAIT) e nunca e' chamada com o lock na mao de fora.
 */
static void
busreset_locked(Bus *b)
{
	ulong w, y;
	int i;

	/* fatia de espera so' para a recuperacao: o barramento pode ter
	 * estourado o orcamento da transacao que falhou */
	w = b->wus;
	y = b->yieldus;
	b->wus = 0;
	b->yieldus = 0;
	sdaout(b, 1);
	if(sclhigh(b) == 0){
		i2cdelay(b);
		for(i = 0; i < 9 && !i2cpinread(b->sda); i++){
			sclout(b, 0);
			i2cdelay(b);
			sclout(b, 1);
			i2cdelay(b);
		}
		/* STOP: SDA sobe com o SCL alto */
		sclout(b, 0);
		i2cdelay(b);
		sdaout(b, 0);
		i2cdelay(b);
		sclout(b, 1);
		i2cdelay(b);
		sdaout(b, 1);
		i2cdelay(b);
	}
	if(b->wus > RESETWAIT)
		b->stuck = 1;
	b->wus = w;
	b->yieldus = y;
}

void
i2cbusreset(int bi)
{
	Bus *b;

	if(bi < 0 || bi >= Ni2cbus)
		return;
	b = &i2cbus[bi];
	qlock(&b->lk);
	b->wus = 0;
	b->yieldus = 0;
	busreset_locked(b);
	qunlock(&b->lk);
}

void
i2cslow(int bi, int us)
{
	if(bi < 0 || bi >= Ni2cbus)
		return;
	if(us <= 0)
		us = I2CDLY_SENS;
	i2cbus[bi].dly = us;
}

static void
start(Bus *b)
{
	b->phase = PHSTART;
	sdaout(b, 1);
	sclout(b, 1);
	i2cdelay(b);
	sdaout(b, 0);
	i2cdelay(b);
	sclout(b, 0);
	i2cdelay(b);
}

static void
stop(Bus *b)
{
	/* NAO mexe em b->phase: se a transacao falhou, a fase gravada e' a
	 * do ponto da falha e e' ela que o log de timeout mostra */
	/* garante SCL baixo antes de mexer no SDA (senao vira START) */
	sclout(b, 0);
	i2cdelay(b);
	sdaout(b, 0);
	i2cdelay(b);
	sclout(b, 1);
	i2cdelay(b);
	sdaout(b, 1);
	i2cdelay(b);
}

/*
 * Envia um byte e le' o ACK.  Devolve 0 no ACK, 1 no NACK e -1 se
 * estourou o teto (escravo segurando o clock ou orcamento).
 */
static int
putbyte(Bus *b, int v)
{
	int i, ack;

	if(overbudget(b))
		return -1;
	for(i = 7; i >= 0; i--){
		sdaout(b, (v>>i)&1);
		i2cdelay(b);
		if(sclhigh(b) < 0)
			return -1;
		i2cdelay(b);
		sclout(b, 0);
		i2cdelay(b);
	}
	sdaout(b, 1);
	i2cdelay(b);
	if(sclhigh(b) < 0)
		return -1;
	i2cdelay(b);
	ack = i2cpinread(b->sda);
#ifdef FAULTTEST
	if(b->fault == FaultNack && b->phase == PHADDR)
		ack = 1;
#endif
	sclout(b, 0);
	i2cdelay(b);
	return ack ? 1 : 0;
}

/* Le' um byte; nack=1 manda NACK (solta o SDA), nack=0 manda ACK. */
static int
getbyte(Bus *b, int nack)
{
	int i, v;

	if(overbudget(b))
		return -1;
	v = 0;
	sdaout(b, 1);
	for(i = 0; i < 8; i++){
		i2cdelay(b);
		if(sclhigh(b) < 0)
			return -1;
		i2cdelay(b);
		v = (v<<1) | i2cpinread(b->sda);
		sclout(b, 0);
		i2cdelay(b);
	}
	sdaout(b, nack);
	i2cdelay(b);
	if(sclhigh(b) < 0)
		return -1;
	i2cdelay(b);
	sclout(b, 0);
	i2cdelay(b);
	sdaout(b, 1);
	return v;
}

/*
 * Transacao generica: START, [addr+W, registrador de 1 ou 2 bytes,
 * START repetido], addr+R para leitura, n bytes, STOP.
 *
 *   regsz 0 -> sem fase de registrador (barramento cru: SHT40 manda 1
 *              byte de comando e depois le' 6 bytes sem subendereco)
 *   regsz 1 -> registrador de 8 bits (SHT40/PCF8563/LSM6DS3)
 *   regsz 2 -> registrador de 16 bits, big-endian (GT911)
 *
 * Devolve 0, I2CERR (-1, NACK/erro de protocolo) ou I2CTMO (-2, teto
 * estourado).  Nunca passa de TMOTRANS microssegundos nominais.
 */
static int
xfer(Bus *b, int addr, int reg, int regsz, void *buf, int n, int rd)
{
	uchar *p;
	int i, v;

	p = buf;
	if(addr < 0 || addr > 0x7f || n < 0)
		return I2CERR;
	start(b);
	if(regsz > 0){
		b->phase = PHADDR;
		if((v = putbyte(b, addr<<1)) < 0)
			goto tmo;
		if(v != 0)
			goto nack;
		b->phase = PHREG;
		if(regsz > 1 && (v = putbyte(b, (reg>>8) & 0xff)) != 0){
			if(v < 0)
				goto tmo;
			goto nack;
		}
		if((v = putbyte(b, reg & 0xff)) != 0){
			if(v < 0)
				goto tmo;
			goto nack;
		}
		if(rd)
			start(b);		/* START repetido */
	}
	if(rd){
		b->phase = PHADDR;
		if((v = putbyte(b, (addr<<1)|1)) < 0)
			goto tmo;
		if(v != 0)
			goto nack;
		b->phase = PHDATA;
		for(i = 0; i < n; i++){
			v = getbyte(b, i == n-1);
			if(v < 0)
				goto tmo;
			p[i] = v;
		}
	}else{
		/* sem registrador a escrita endereca agora; com registrador o
		 * escravo ja' foi enderecado acima e os dados seguem no mesmo
		 * START (nao ha' START repetido em escrita) */
		if(regsz == 0){
			b->phase = PHADDR;
			if((v = putbyte(b, addr<<1)) < 0)
				goto tmo;
			if(v != 0)
				goto nack;
		}
		b->phase = PHDATA;
		for(i = 0; i < n; i++){
			if((v = putbyte(b, p[i])) < 0)
				goto tmo;
			if(v != 0)
				goto nack;
		}
	}
	stop(b);
	return 0;
nack:
	stop(b);
	return I2CERR;
tmo:
	stop(b);
	return I2CTMO;
}

/*
 * Tabela de enderecos desativados (timeouts seguidos).  Devolve 1 se
 * agora nao se deve falar com o endereco (e ja' consumiu a tentativa de
 * retentativa, se era a vez dela).
 */
static ulong
i2cnow(void)
{
	return TK2MS(MACHP(0)->ticks);
}

static int
addrblocked(Bus *b, int addr)
{
	int i;

	for(i = 0; i < NTMO; i++){
		if(b->dead[i].addr != addr || b->dead[i].fails < MAXTMO)
			continue;
		if((long)(i2cnow() - b->dead[i].next) < 0)
			return 1;
		b->dead[i].wait *= 2;
		if(b->dead[i].wait > DEADMAX)
			b->dead[i].wait = DEADMAX;
		b->dead[i].next = i2cnow() + b->dead[i].wait;
		return 0;		/* deixa passar uma tentativa */
	}
	return 0;
}

/*
 * Contabiliza um timeout.  Devolve 1 quando o endereco acabou de ser
 * desativado (o chamador loga fora do lock) e 0 no resto.
 */
static int
failaddr(Bus *b, int addr)
{
	int i, freeslot, r;

	freeslot = -1;
	r = 0;
	for(i = 0; i < NTMO; i++){
		if(b->dead[i].addr == addr)
			break;
		if(b->dead[i].addr == 0 && freeslot < 0)
			freeslot = i;
	}
	/*
	 * Table full: an address that is not disabled yet gives its place.
	 * The boot scan of a stuck bus leaves one timeout for each of its
	 * first addresses, where there is no chip: they filled the table for
	 * good and the real ones were never disabled.
	 */
	if(i == NTMO && freeslot < 0)
		for(freeslot = NTMO-1; freeslot >= 0; freeslot--)
			if(b->dead[freeslot].fails < MAXTMO)
				break;
	if(i == NTMO){
		if(freeslot < 0)
			return 0;	/* tabela cheia: so' loga o timeout */
		i = freeslot;
		b->dead[i].addr = addr;
		b->dead[i].fails = 0;
	}
	if(b->dead[i].fails < MAXTMO && ++b->dead[i].fails == MAXTMO){
		b->dead[i].wait = DEADMIN;
		b->dead[i].next = i2cnow() + DEADMIN;
		r = 1;
	}
	return r;
}

/* ACK: o endereco esta' vivo de novo */
static int
i2cokaddr(Bus *b, int addr)
{
	int i, wasdead;

	for(i = 0; i < NTMO; i++)
		if(b->dead[i].addr == addr){
			wasdead = b->dead[i].fails >= MAXTMO;
			/* o ACK rearma de verdade: sem isto o endereco voltava
			 * a ser pulado nas RETRYDEAD chamadas seguintes, mesmo
			 * depois de responder ("voltou" so' no log). */
			b->dead[i].addr = 0;
			b->dead[i].fails = 0;
			return wasdead;
		}
	return 0;
}

int
i2cdead(int bi, int addr)
{
	int i;

	if(bi < 0 || bi >= Ni2cbus)
		return 0;
	for(i = 0; i < NTMO; i++)
		if(i2cbus[bi].dead[i].addr == addr && i2cbus[bi].dead[i].fails >= MAXTMO)
			return 1;
	return 0;
}

/* contagem de timeouts (o touch usa para desistir do GT911) */
ulong
i2ctmo(int bi)
{
	if(bi < 0 || bi >= Ni2cbus)
		return 0;
	return i2cbus[bi].ntmo;
}

/* rearma tudo (tabela de desativados, flag de barramento preso) */
void
i2crevive(int bi)
{
	Bus *b;
	int i;

	if(bi < 0 || bi >= Ni2cbus)
		return;
	b = &i2cbus[bi];
	qlock(&b->lk);
	for(i = 0; i < NTMO; i++){
		b->dead[i].addr = 0;
		b->dead[i].fails = 0;
	}
	b->stuck = 0;
	b->wus = b->yieldus = 0;
	qunlock(&b->lk);
	/* o limite de log NAO e' rearmado aqui de proposito: um revive nao
	 * pode transformar 3 linhas de timeout em 3 por tentativa */
}

/*
 * Resumo para o /dev/i2cctl e para a linha do beat:
 *   "bus0 tx=812 tmo=0 err=3 skip=0 mortos=0 | bus1 tx=4210 tmo=9 err=0 skip=200 mortos=1"
 */
/* the last failure (address/phase, kind, uptime) and the recoveries */
static char*
laststr(Bus *b, char *p, char *e)
{
	if(b->lastaddr == 0)
		p = seprint(p, e, " last=-");
	else
		p = seprint(p, e, " last=0x%.2ux/%s/%s@%luds", b->lastaddr,
			phasename[b->lastphase], b->lasterr == I2CTMO ? "timeout" : "nack",
			b->lastms/1000);
	return seprint(p, e, " back=%lud sdalow=%lud", b->nback, b->nstuck);
}

char*
i2cstatstr(char *buf, int n)
{
	char *p, *e;
	int i, k, nd;

	p = buf;
	e = buf + n;
	p = seprint(p, e, "bus0 tx=%lud tmo=%lud err=%lud skip=%lud dead=", 
		i2cbus[0].ntx, i2cbus[0].ntmo, i2cbus[0].nerr, i2cbus[0].nskip);
	for(i = 0, nd = 0; i < NTMO; i++)
		if(i2cbus[0].dead[i].addr && i2cbus[0].dead[i].fails >= MAXTMO){
			p = seprint(p, e, "%s0x%.2ux", nd ? "," : "", i2cbus[0].dead[i].addr);
			nd++;
		}
	if(nd == 0)
		p = seprint(p, e, "-");
	p = seprint(p, e, " stretch=%ludus tmostretch=%ludus limit=%dus",
		i2cbus[0].maxstretch, i2cbus[0].tmostretch, i2cbus[0].sclwait);
	p = laststr(&i2cbus[0], p, e);
	p = seprint(p, e, " | bus1 tx=%lud tmo=%lud err=%lud skip=%lud dead=",
		i2cbus[1].ntx, i2cbus[1].ntmo, i2cbus[1].nerr, i2cbus[1].nskip);
	for(i = 0, k = 0; i < NTMO; i++)
		if(i2cbus[1].dead[i].addr && i2cbus[1].dead[i].fails >= MAXTMO){
			p = seprint(p, e, "%s0x%.2ux", k ? "," : "", i2cbus[1].dead[i].addr);
			k++;
		}
	if(k == 0)
		p = seprint(p, e, "-");
	p = laststr(&i2cbus[1], p, e);
	seprint(p, e, "\n");
	return buf;
}

/*
 * Uma transacao completa: lock, orcamento, contabilidade, recuperacao e
 * log (fora do lock).  Todas as chamadas de leitura/escrita passam aqui.
 */
static int
i2cxfer(int bi, int addr, int reg, int regsz, void *buf, int n, int rd)
{
	Bus *b;
	ulong wus, vus;
	int phase, r, killed, revived;

	if(bi < 0 || bi >= Ni2cbus)
		return I2CERR;
	b = &i2cbus[bi];
	qlock(&b->lk);
	if(addrblocked(b, addr)){
		b->nskip++;
		qunlock(&b->lk);
		return I2CTMO;		/* nao toca no barramento */
	}
	b->vus = b->wus = 0;
	b->yieldus = 0;
	b->addr = addr;
	b->phase = PHIDLE;
	b->ntx++;
	/*
	 * SDA low on an idle bus: a slave stopped in the middle of a byte or
	 * of an ACK.  No START can be made, and every address would seem to
	 * answer (the low SDA reads as its ACK).  Clock it out first.
	 */
	if(!i2cpinread(b->sda)){
		busreset_locked(b);
		b->nstuck++;
	}
	if(!i2cpinread(b->sda)){
		b->phase = PHSTART;
		r = I2CTMO;
	}else{
#ifdef FAULTTEST
		b->fault = faultop(FaultI2c, addr);
#endif
		r = xfer(b, addr, reg, regsz, buf, n, rd);
#ifdef FAULTTEST
		b->fault = 0;		/* the bus is free for the recovery below */
#endif
	}
	if(b->tbuf)
		microdelay(b->tbuf);	/* bus-free time before the next packet */
	/* a fase e o orcamento consumido sao os da transacao que falhou:
	 * a recuperacao abaixo zera wus/yieldus e mexeria no log */
	wus = b->wus;
	vus = b->vus;
	phase = b->phase;
	killed = revived = 0;
	if(r == 0)
		revived = i2cokaddr(b, addr);
	else if(r == I2CTMO){
		b->ntmo++;
		killed = failaddr(b, addr);
		/* o barramento pode ter ficado preso: 9 pulsos + STOP */
		b->wus = b->yieldus = 0;
		busreset_locked(b);
	}else
		b->nerr++;
	if(revived)
		b->nback++;
	if(r != 0){
		b->lastaddr = addr;
		b->lastphase = phase;
		b->lasterr = r;
		b->lastms = i2cnow();
	}
	qunlock(&b->lk);

	/* log fora do lock (print pode ser lento; nunca com o barramento preso) */
	if(r == I2CTMO){
		int log;

		if(b->logaddr != addr){
			b->logaddr = addr;
			b->nlog = 0;
		}
		b->nlog++;
		log = b->nlog <= NFLOG || (b->nlog % TRACELOG) == 0;
		if(log)
			print("i2c: %s: timeout addr=0x%.2ux phase=%s wait=%ludus total=%ludus (%d)\n",
				b->name, addr, phasename[phase < nelem(phasename) ? phase : PHIDLE],
				wus, vus, b->nlog);
	}
	if(killed)
		print("i2c: %s: 0x%.2ux disabled after %d timeouts; \"echo rescan > /dev/i2cctl\" rearms it\n",
			b->name, addr, MAXTMO);
	if(revived)
		print("i2c: %s: 0x%.2ux is back\n", b->name, addr);
	return r;
}

int
i2cwrite(int bi, int addr, int reg, int regsz, void *buf, int n)
{
	return i2cxfer(bi, addr, reg, regsz, buf, n, 0);
}

int
i2cread(int bi, int addr, int reg, int regsz, void *buf, int n)
{
	if(n <= 0)
		return I2COK;
	return i2cxfer(bi, addr, reg, regsz, buf, n, 1);
}

/*
 * So' o endereco (probe e varredura): START + addr+W + STOP, sem dados.
 * ACK = 0.  Passa pelo i2cxfer, entao tem o mesmo lock, orcamento,
 * tabela de desativados e log que qualquer outra transacao.
 */
int
i2cprobe(int bi, int addr)
{
	if(bi < 0 || bi >= Ni2cbus)
		return I2CERR;
	return i2cxfer(bi, addr, 0, 0, nil, 0, 0);
}

/* o que a Seeed pos nesse barramento (rotulo da varredura) */
static char*
known(int a)
{
	switch(a){
	case 0x44: return " (SHT40 temp/umid)";
	case 0x51: return " (PCF8563 rtc)";
	case 0x55: return " (BQ27220 gauge: /dev/battery)";
	case 0x6a: return " (LSM6DS3TR-C imu)";
	case 0x6b: return " (LSM6DS3TR-C imu, SA0=1)";
	case 0x5d: return " (GT911 touch, bus 1)";
	case 0x14: return " (GT911 touch alt, bus 1)";
	}
	return "";
}

/*
 * Varredura do barramento dos sensores: 0x08..0x77, um ACK por
 * endereco.  Guarda o texto em scanbuf (/dev/scan) e imprime cada
 * dispositivo.  Nao roda com o barramento travado (QEMU/sem pull-up):
 * seriam 112 timeouts sem nenhuma informacao util.
 */
void
i2cscan(void)
{
	Bus *b;
	char *e, *ee;
	int a, n, r, tmo;

	b = &i2cbus[I2CSENS];
	e = scanbuf;
	ee = scanbuf + sizeof scanbuf;
	e = seprint(e, ee, "i2c: scanning the sensor bus (scl=gpio%d sda=gpio%d)\n",
		b->scl, b->sda);
	if(i2cpinread(b->scl) == 0 || i2cpinread(b->sda) == 0){
		e = seprint(e, ee, "i2c: bus idles at scl=%d sda=%d: scan cancelled\n",
			i2cpinread(b->scl), i2cpinread(b->sda));
		print("i2c: scan cancelled (bus has no pull-up: scl=%d sda=%d)\n",
			i2cpinread(b->scl), i2cpinread(b->sda));
		nscan = 0;
		return;
	}
	n = 0;
	tmo = 0;
	for(a = SCANLO; a <= SCANHI; a++){
		r = i2cprobe(I2CSENS, a);
		if(r != 0){
			/* barramento morto: nao insiste em 112 enderecos */
			if(r == I2CTMO && ++tmo >= 8){
				print("i2c: scan aborted (bus stuck at 0x%.2ux)\n", a);
				e = seprint(e, ee, "i2c: scan aborted (bus stuck)\n");
				nscan = n;
				return;
			}
			if(r != I2CTMO)
				tmo = 0;
			continue;
		}
		tmo = 0;
		n++;
		e = seprint(e, ee, "i2c: scan 0x%2.2ux ok%s\n", a, known(a));
		print("i2c: scan 0x%2.2ux ok%s\n", a, known(a));
	}
	e = seprint(e, ee, "i2c: %d device(s) on the sensor bus\n", n);
	print("i2c: %d device(s) on the sensor bus\n", n);
	nscan = n;
}

/* texto da ultima varredura ( /dev/scan ) */
char*
i2cscanstr(void)
{
	if(nscan < 0)
		return "i2c: no scan has run yet\n";
	return scanbuf;
}

/*
 * Chamado uma vez no kdemoproc, antes dos probes (mas depois do
 * epdinit/touchinit, que tambem usam o i2c).  Configura os pads dos dois
 * barramentos como entrada com pull-up (ociosos em 1), deixa o
 * barramento dos sensores limpo e varre.  Nunca falha: sem pull-up o que
 * acontece e' a varredura ser cancelada e cada probe devolver erro.
 */
int
i2cinit(void)
{
	Bus *b;
	int i;

	for(i = 0; i < Ni2cbus; i++){
		b = &i2cbus[i];
		i2cpinconf(b->scl, 1, 1);
		i2cpinconf(b->sda, 1, 1);
		i2cpinset(b->scl, 0);		/* latch em 0: so' o output enable mexe na linha */
		i2cpinset(b->sda, 0);
	}
	microdelay(10);
	for(i = 0; i < Ni2cbus; i++)
		i2cbus[i].nopullup = i2cpinread(i2cbus[i].scl) == 0;
	print("i2c: sensors scl=gpio%d sda=gpio%d, touch scl=gpio%d sda=gpio%d (~%d kHz)\n",
		i2cbus[I2CSENS].scl, i2cbus[I2CSENS].sda,
		i2cbus[I2CTOUCH].scl, i2cbus[I2CTOUCH].sda,
		500/i2cbus[I2CSENS].dly);
	print("i2c: per-transaction cap: wait %d us, total %d us (sensors: wait %d us, total %d us, stretch %d us/bit), sched every %d us\n",
		TMOWAIT, TMOTRANS,
		i2cbus[I2CSENS].nopullup ? TMOWAIT : TMOWAIT_SENS,
		i2cbus[I2CSENS].nopullup ? TMOTRANS : TMOTRANS_SENS,
		i2cbus[I2CSENS].nopullup ? SCLWAIT : SCLWAIT_SENS, YIELDUS);
	print("i2c: idle scl=%d sda=%d (sensors), scl=%d sda=%d (touch)\n",
		i2cpinread(i2cbus[I2CSENS].scl), i2cpinread(i2cbus[I2CSENS].sda),
		i2cpinread(i2cbus[I2CTOUCH].scl), i2cpinread(i2cbus[I2CTOUCH].sda));
	i2cbusreset(I2CSENS);
	i2cscan();
	return 0;
}
