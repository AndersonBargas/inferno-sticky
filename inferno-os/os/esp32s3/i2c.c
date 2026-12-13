/*
 * I2C por bit-bang no ESP32-S3 (dreno aberto emulado), dois barramentos.
 *
 * O kernel nao tem driver de I2C nem interrupcoes, e o padrão que ja'
 * funcionou no silicio e' o do touch (touch.c, §57.2): GPIO como saida
 * aberta emulada, clock por microdelay() e recuperacao de barramento.
 * Este arquivo e' aquele codigo generalizado, para que o touch e os
 * sensores usem o mesmo motor com um lock proprio por barramento.
 *
 * Barramentos do reTerminal Sticky (Seeed "Hardware Overview" e o
 * manifest do solar_os, boards/manifests/seeed_reterminal_sticky.toml):
 *
 *   bus 0 "sensores"  SCL=GPIO0  SDA=GPIO1
 *     0x44 SHT40          temperatura/umidade
 *     0x51 PCF8563        RTC
 *     0x55 BQ27220        fuel gauge (/dev/battery, bq27220.c)
 *     0x6A LSM6DS3TR-C    IMU 6 eixos (SA0=0; 0x6B se SA0=1)
 *
 *   bus 1 "touch"     SCL=GPIO2  SDA=GPIO3
 *     0x5D GT911          painel capacitivo (0x14 no reset com INT alto)
 *
 * Sao dois barramentos fisicos distintos -- o GT911 tem pull-ups proprios
 * (R73/R74) e o trilho TP_3V3 chaveado pelo GPIO42; os sensores ficam no
 * I2C0 do modulo, com pull-ups da placa e sempre alimentados.  Ainda
 * assim pode haver duas tarefas falando ao mesmo tempo (o kproc do touch
 * e o shell lendo /dev/th), entao cada barramento tem o seu QLock: uma
 * transacao inteira e' atomica.
 *
 * ## Blindagem (§65): nenhuma espera sem teto
 *
 * O escalonador do Inferno e' **cooperativo**: um kproc que gira sem
 * chamar sched() congela o sistema inteiro (console, wm, touch).  O
 * bit-bang original tinha laco limitado por *iteracoes*, mas sem teto de
 * tempo, sem ceder a CPU e sem desistir do escravo -- um barramento preso
 * (clock stretching do GT911, SDA em 0 por ruido, pull-up fraco) podia
 * segurar a CPU por dezenas de ms por transacao, a cada 20 ms, para
 * sempre.  Agora:
 *
 *   1. **Orcamento por transacao**, em microssegundos nominais (cada
 *      microdelay(1) das esperas vale 1 us; cada flanco vale b->dly):
 *        TMOWAIT  = 4 ms de *espera* (SCL/SDA) por transacao;
 *        TMOTRANS = 60 ms de tempo total (clock incluso).
 *      Estourou: aborta no meio do bit, devolve I2CTMO (-2), reseta o
 *      barramento (9 pulsos + STOP) e conta para desativar o endereco.
 *   2. **sched() dentro da espera** (a cada YIELDUS de espera): um
 *      escravo segurando o SCL nao impede o resto do sistema de rodar.
 *   3. **Desativacao por endereco**: MAXTMO=3 timeouts seguidos e o
 *      endereco entra numa tabela de "nao falar" -- as chamadas
 *      seguintes devolvem na hora (I2CTMO) sem tocar no barramento, e a
 *      cada RETRYDEAD chamadas uma tentativa de verdade e' feita, para
 *      o chip voltar sozinho se o problema foi transitorio.  O driver do
 *      touch desiste de vez (`touchok=0`); os sensores so' passam a
 *      responder erro.  `echo rescan > /dev/i2cctl` rearma tudo.
 *   4. **Nada de print com o lock na mao**: a linha de timeout
 *      (`i2c: <bus>: timeout addr=0x51 fase=dados espera=4212us
 *      total=18450us`) sai depois do qunlock, e e' limitada (3 por
 *      endereco, depois 1 em 64), para o console nao virar metralhadora.
 *   5. **Sem dormir no caminho do I2C**: o QLock so' e' tomado por
 *      transacoes de duracao limitada, entao a espera por ele tambem e'
 *      limitada; nao ha sleep()/wakeup() no meio de um bit.
 *
 * `i2cstatstr()` devolve um resumo (transacoes, timeouts, desativados)
 * para o `/dev/i2cctl` e para uma linha do `beat:` -- se o travamento
 * for de I2C, os numeros aparecem na ultima batida antes do silencio.
 *
 * ## Fallback sem hardware
 *
 * Sem ACK (QEMU nao emula os chips, ou placa sem o sensor) a transacao
 * devolve I2CERR (-1) e cada driver trata como "ausente": `rtcok=0`,
 * `thok=0`, `imuok=0`, `touchok=0`.  Nenhum kproc a mais, nenhum laco,
 * o boot segue igual.  Com o SCL preso (QEMU, sem pull-up) a primeira
 * espera de cada bit estoura SCLWAIT e a transacao morre em I2CTMO; a
 * varredura e' cancelada para o boot nao gastar tempo em 112 enderecos
 * num barramento morto.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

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

	SCLWAIT		= 200,	/* tentativas por bit (200 us de clock stretching) */
	I2CDLY_SENS	= 5,	/* ~100 kHz */
	I2CDLY_TOUCH	= 3,	/* ~160 kHz (o que o GT911 ja' usava) */

	/* tetos de tempo, em us nominais (1 unidade = microdelay(1)) */
	TMOWAIT		= 4000,	/* espera (SCL/SDA) por transacao: 4 ms */
	TMOTRANS	= 60000,/* duracao total por transacao: 60 ms */
	YIELDUS		= 256,	/* sched() a cada ~0,25 ms de espera */
	RESETWAIT	= 4000,	/* orcamento da recuperacao do barramento */

	MAXTMO		= 3,	/* timeouts seguidos -> endereco desativado */
	NTMO		= 8,	/* tamanho da tabela de desativados */
	RETRYDEAD	= 256,	/* desativado: 1 tentativa a cada N chamadas */
	NFLOG		= 3,	/* primeiros timeouts logados por endereco */
	TRACELOG	= 64,	/* depois, 1 em N */

	SCANLO		= 0x08,
	SCANHI		= 0x77,
	SCANMAX		= 400,	/* texto da varredura em i2cscanstr() */
	I2CSTATMAX	= 192,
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
	"idle", "start", "endereco", "registrador", "dados", "stop",
};

#define	W1TS(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))
#define	W1TC(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))

typedef struct Bus	Bus;
struct Bus
{
	int	scl;
	int	sda;
	int	dly;		/* microdelay por flanco */
	char	*name;
	QLock	lk;		/* uma transacao inteira e' atomica */
	int	stuck;		/* SCL nao subiu: sem pull-up (QEMU) */
	int	phase;		/* fase corrente (log de timeout) */
	int	addr;		/* endereco da transacao corrente */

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
		int	skip;
	} dead[NTMO];

	/* limite do log por endereco */
	int	logaddr;
	int	nlog;
};

static Bus i2cbus[Ni2cbus] = {
	{ 0, 1, I2CDLY_SENS,  "sensores" },
	{ 2, 3, I2CDLY_TOUCH, "touch" },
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
		i2cpinset(b->sda, 1);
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
		i2cpinset(b->scl, 1);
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
	if(b->wus > TMOWAIT || b->vus > TMOTRANS){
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
	int i;

	sclout(b, 1);
	if(i2cpinread(b->scl))
		return 0;
	for(i = 0; i < SCLWAIT; i++){
		microdelay(1);
		b->wus++;
		b->vus++;
		maybeYield(b);
		if(i2cpinread(b->scl))
			return 0;
		if(overbudget(b))
			return -1;
	}
	b->stuck = 1;
	return -1;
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
static int
addrblocked(Bus *b, int addr)
{
	int i;

	for(i = 0; i < NTMO; i++){
		if(b->dead[i].addr != addr || b->dead[i].fails < MAXTMO)
			continue;
		if(b->dead[i].skip > 0){
			b->dead[i].skip--;
			return 1;
		}
		b->dead[i].skip = RETRYDEAD;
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
	if(i == NTMO){
		if(freeslot < 0)
			return 0;	/* tabela cheia: so' loga o timeout */
		i = freeslot;
		b->dead[i].addr = addr;
		b->dead[i].fails = 0;
		b->dead[i].skip = 0;
	}
	if(b->dead[i].fails < MAXTMO && ++b->dead[i].fails == MAXTMO){
		b->dead[i].skip = RETRYDEAD;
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
			b->dead[i].skip = 0;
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
		b->dead[i].skip = 0;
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
char*
i2cstatstr(char *buf, int n)
{
	char *p, *e;
	int i, k, nd;

	p = buf;
	e = buf + n;
	p = seprint(p, e, "bus0 tx=%lud tmo=%lud err=%lud skip=%lud mortos=", 
		i2cbus[0].ntx, i2cbus[0].ntmo, i2cbus[0].nerr, i2cbus[0].nskip);
	for(i = 0, nd = 0; i < NTMO; i++)
		if(i2cbus[0].dead[i].addr && i2cbus[0].dead[i].fails >= MAXTMO){
			p = seprint(p, e, "%s0x%.2ux", nd ? "," : "", i2cbus[0].dead[i].addr);
			nd++;
		}
	if(nd == 0)
		p = seprint(p, e, "-");
	p = seprint(p, e, " | bus1 tx=%lud tmo=%lud err=%lud skip=%lud mortos=",
		i2cbus[1].ntx, i2cbus[1].ntmo, i2cbus[1].nerr, i2cbus[1].nskip);
	for(i = 0, k = 0; i < NTMO; i++)
		if(i2cbus[1].dead[i].addr && i2cbus[1].dead[i].fails >= MAXTMO){
			p = seprint(p, e, "%s0x%.2ux", k ? "," : "", i2cbus[1].dead[i].addr);
			k++;
		}
	if(k == 0)
		p = seprint(p, e, "-");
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
	r = xfer(b, addr, reg, regsz, buf, n, rd);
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
			print("i2c: %s: timeout addr=0x%.2ux fase=%s espera=%ludus total=%ludus (%d)\n",
				b->name, addr, phasename[phase < nelem(phasename) ? phase : PHIDLE],
				wus, vus, b->nlog);
	}
	if(killed)
		print("i2c: %s: 0x%.2ux desativado apos %d timeouts; \"echo rescan > /dev/i2cctl\" rearma\n",
			b->name, addr, MAXTMO);
	if(revived)
		print("i2c: %s: 0x%.2ux voltou\n", b->name, addr);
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
	case 0x5d: return " (GT911 touch, barramento 1)";
	case 0x14: return " (GT911 touch alt, barramento 1)";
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
	e = seprint(e, ee, "i2c: varredura do barramento dos sensores (scl=gpio%d sda=gpio%d)\n",
		b->scl, b->sda);
	if(i2cpinread(b->scl) == 0 || i2cpinread(b->sda) == 0){
		e = seprint(e, ee, "i2c: barramento ocioso em scl=%d sda=%d: varredura cancelada\n",
			i2cpinread(b->scl), i2cpinread(b->sda));
		print("i2c: varredura cancelada (barramento sem pull-up: scl=%d sda=%d)\n",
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
				print("i2c: varredura abortada (barramento travado em 0x%.2ux)\n", a);
				e = seprint(e, ee, "i2c: varredura abortada (barramento travado)\n");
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
	e = seprint(e, ee, "i2c: %d dispositivo(s) no barramento dos sensores\n", n);
	print("i2c: %d dispositivo(s) no barramento dos sensores\n", n);
	nscan = n;
}

/* texto da ultima varredura ( /dev/scan ) */
char*
i2cscanstr(void)
{
	if(nscan < 0)
		return "i2c: varredura ainda nao rodou\n";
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
		i2cpinset(b->scl, 1);		/* latch alto antes de soltar */
		i2cpinset(b->sda, 1);
	}
	print("i2c: sensores scl=gpio%d sda=gpio%d, touch scl=gpio%d sda=gpio%d (~%d kHz)\n",
		i2cbus[I2CSENS].scl, i2cbus[I2CSENS].sda,
		i2cbus[I2CTOUCH].scl, i2cbus[I2CTOUCH].sda,
		500/i2cbus[I2CSENS].dly);
	print("i2c: teto por transacao: espera %d us, total %d us, sched a cada %d us\n",
		TMOWAIT, TMOTRANS, YIELDUS);
	print("i2c: ocioso scl=%d sda=%d (sensores), scl=%d sda=%d (touch)\n",
		i2cpinread(i2cbus[I2CSENS].scl), i2cpinread(i2cbus[I2CSENS].sda),
		i2cpinread(i2cbus[I2CTOUCH].scl), i2cpinread(i2cbus[I2CTOUCH].sda));
	i2cbusreset(I2CSENS);
	i2cscan();
	return 0;
}
