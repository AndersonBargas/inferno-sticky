/*
 * Relogio do kernel: SYSTIMER do SoC (UNIT0) + interrupcao de nivel 1.
 *
 * Ate o round 69 este arquivo era so' leitura de tempo: o SYSTIMER ja'
 * contava (o epd.c usa UNIT0 como cronometro desde o §61), mas nada
 * chamava checkalarms()/hzclock(), entao `sys->sleep' nunca voltava e o
 * kernel nao tinha preempcao.  Agora o COMP0 do UNIT0 e' um alarme
 * PERIODICO de 1/HZ (10 ms) que entra por uma linha de CPU de nivel 1
 * (linha 1, ver intr.c) e faz o que os outros ports do Inferno fazem no
 * handler do relogio:
 *
 *   m->ticks++            -- a base de Sys->millisec, /dev/time e do
 *                            tfn() do tsleep (proc.c)
 *   checkalarms()         -- acorda quem estourou o tsleep (port/alarm.c)
 *   clock0link            -- callbacks periodicos (dis.c/random.c)
 *
 * O periodo e' do hardware (TARGET0_PERIOD_MODE): nao ha recarga no
 * handler, entao um handler lento nao perde o ritmo -- o pendente
 * acumula e o proximo ISR paga a divida (contado em clocklost).
 *
 * Por que nao o CCOMPARE do core (TIMER_HZ em mem.h): o CCOMPARE0 do
 * Xtensa e' o timer do core, que a IDF usa para o tick do FreeRTOS; o
 * SYSTIMER e' o relogio que este port ja' usa para medir (epd/beat) e o
 * mesmo que o esp_timer do blob de WiFi usa.  Um so' contador para tudo.
 *
 * Preempcao: ligada por CLOCKPREEMPT (default 0 nesta rodada; ver
 * docs/port-plan.md §69).  Quando ligada, sched() s'o' e' chamado se
 * WINDOWBASE==0 -- com uma janela rotacionada (dentro de um callx8 a ROM)
 * o setlabel/gotolabel do Inferno nao salva WINDOWBASE e trocar de
 * processo ali corromperia os registradores.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

enum {
	CCOMPARE0	= 0x60023000 + 0x48,	/* SYSTIMER CCOMPARE0 (nao usado) */

	/* SYSTIMER (soc/esp32s3/register/soc/systimer_struct.h) */
	SYSTIMER	= 0x60023000,
	STCONF		= 0x00,		/* CLK_EN[31] UNIT0_WORK_EN[30] T0_WORK_EN[24] */
	STUNIT0_OP	= 0x04,		/* UPDATE[30] -> VALUE_VALID[29] */
	STTARGET0_LO	= 0x20,
	STTARGET0_HI	= 0x1c,
	STTARGET0_CONF	= 0x34,		/* PERIOD[25:0] PERIOD_MODE[30] UNIT_SEL[31] */
	STUNIT0_VALUE_HI = 0x40,
	STUNIT0_VALUE_LO = 0x44,
	STCOMP0_LOAD	= 0x50,		/* pulso: aplica o target */
	STINT_ENA	= 0x64,
	STINT_CLR	= 0x6c,
	STINT_ST	= 0x70,

	STCLK_EN	= 1UL<<31,
	STUNIT0_WORK_EN	= 1UL<<30,
	STTARGET0_WORK_EN = 1UL<<24,
	STUPDATE	= 1UL<<30,
	STVALID		= 1UL<<29,
	STPERIOD_MODE	= 1UL<<30,
	STTICKHZ	= 16000000,	/* XTAL 40 MHz / 2.5 (systimer.c da IDF) */
	STTICKUS	= 16,		/* ticks por microssegundo */

	ETS_SYSTIMER0	= 57,		/* ETS_SYSTIMER_TARGET0_INTR_SOURCE */
	ClockCpuInt	= 1,		/* linha de CPU (nivel 1, livre) */
};

/*
 * Clock da CPU.  O kernel sobe a 80 MHz (o bootloader da IDF deixa o
 * SOC_CLK em PLL/6; ver `psram: clk core=80' no boot).  O S3 faz 160 e
 * 240 MHz e a unica coisa que muda junto e' o clock do MSPI (SPI0/1, onde
 * vivem flash e PSRAM): por isso o cpuset() reescala os divisores do MSPI
 * ANTES de trocar a frequencia, mantendo flash em 80 MHz e PSRAM em
 * 40 MHz (as duas coisas que nao podem mudar de ritmo sem re-tuning de
 * dummy cycles).  APB (UART) continua em 80 MHz; o SYSTIMER do epd.c
 * tambem nao depende disso.
 *
 * 240 MHz fica de fora: a IDF ainda mexe nos dbias analogicos via
 * REGI2C (g_*_dbias_pvt_240m, calibrados do efuse no boot) e sem isso a
 * margem de tensao nao e' garantida.
 */
enum {
	SYSTEMBASE	= 0x600C0000,
	CPU_PER_CONF	= 0x10,		/* SYSTEM_CPUPERIOD_SEL [1:0] */
	SYSCLK_CONF	= 0x60,		/* SYSTEM_SOC_CLK_SEL [11:10] */
	SPI0BASE	= 0x60003000,	/* MSPI cache (flash+psram) */
	SPI1BASE	= 0x60002000,	/* MSPI comandos */
	MSPI_CORE_CLK_SEL = 0xEC,	/* 0=80 1=120 2=160 3=240 MHz */
	RTCBASE		= 0x60008000,
	RTC_DATE	= 0x1FC,	/* RTC_CNTL_DATE: LDO slaves [18:13] */
	MSPI_CLOCK	= 0x14,		/* divisor do flash (SPI1) */
	MSPI_SRAMCLK	= 0x50,		/* divisor da PSRAM (SPI0) */
	CLKCNT_N_S	= 12,
	CLKCNT_H_S	= 6,
	CLKCNT_L_S	= 0,
	CLK_EQU_SYSCLK	= 1UL<<31,
};

int clockmhz = 80;

/* ------------------------------------------------------------------ */
/* estado do relogio */

typedef struct Clock0link Clock0link;
struct Clock0link {
	void		(*f)(void);
	Clock0link	*link;
};

static Clock0link *clock0link;
static Lock	clock0lock;

int	clockpreempt;		/* preempcao no tick (0 = so' acorda alarmes) */
int	clockirqtrace;		/* imprime `irq: N' uma vez por segundo */
ulong	clockirqs;		/* ISRs do relogio desde o boot */
ulong	clocklost;		/* ticks que chegaram atrasados (pendente acumulado) */
ulong	clockps0;		/* PS na primeira inicializacao (WOE/INTLEVEL) */
int	clockok;		/* alarme armado */
static ulong clocklastcount;	/* valor do UNIT0 no ISR anterior */

static ulong
streg(int off)
{
	return *(volatile ulong*)(SYSTIMER+off);
}

static void
stset(int off, ulong v)
{
	*(volatile ulong*)(SYSTIMER+off) = v;
}

/*
 * Le o UNIT0 (52 bits) congelando o valor em UNIT0_VALUE_HI/LO.  Sem o
 * snapshot em UNIT0_OP os registradores de valor nao mudam (foi o que o
 * §61.1 descobriu no silicio).
 */
static uvlong
stread(void)
{
	volatile ulong *op;
	int i;
	uvlong hi;

	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			break;
	hi = streg(STUNIT0_VALUE_HI) & 0xfffff;
	return (hi << 32) | streg(STUNIT0_VALUE_LO);
}

/* tempo em microssegundos desde o boot (wrap de 32 bits ~71 min) */
ulong
clockus(void)
{
	return stread() / STTICKUS;
}

/* ------------------------------------------------------------------ */
/* callbacks periodicos (o addclock0link dos outros ports) */

Timer*
addclock0link(void (*f)(void), int ms)
{
	Clock0link *lp;

	USED(ms);			/* chamado a cada tick, como em js/pxa */
	lp = malloc(sizeof(Clock0link));
	if(lp == nil){
		print("addclock0link: sem memoria\n");
		return nil;
	}
	lp->f = f;
	ilock(&clock0lock);
	lp->link = clock0link;
	clock0link = lp;
	iunlock(&clock0lock);
	return nil;
}

static ulong
windowbase(void)
{
	ulong v;

	asm volatile("rsr %0, windowbase" : "=r"(v));
	return v;
}

/* ------------------------------------------------------------------ */
/*
 * Handler do tick (nivel 1).  Chamado pelo intrdispatch com PS.INTLEVEL=1
 * e EXCM=0; nao pode chamar print() (o fmtlock pode estar com o codigo
 * interrompido) nem dormir.
 */
void
clockintr(Ureg *ur, void *arg)
{
	Clock0link *lp;
	uvlong now;
	ulong d;

	USED(arg);
	/* o pendente e' do proprio COMP0: limpa antes de qualquer coisa */
	stset(STINT_CLR, 1);
	clockirqs++;

	/* atraso: se o contador andou mais de um periodo, o pendente
	 * acumulou (handler lento ou interrupcao mascarada).  O primeiro
	 * ISR so' marca a referencia: entre armar o alarme (no boot, com o
	 * kernel mascarado) e o primeiro processo ligar as interrupcoes
	 * passam varios periodos, e isso nao e' "perda". */
	now = stread();
	d = now / (STTICKHZ/HZ);
	if(clockirqs == 1)
		clocklastcount = d;
	else if(d > clocklastcount + 1)
		clocklost += d - clocklastcount - 1;
	clocklastcount = d;

	m->ticks++;
	if(m->proc != nil)
		m->proc->pc = ur->pc;

	checkalarms();

	if(canlock(&clock0lock)){
		for(lp = clock0link; lp != nil; lp = lp->link)
			if(lp->f != nil)
				lp->f();
		unlock(&clock0lock);
	}

	/*
	 * Preempcao: so' com a janela em repouso.  sched() daqui roda o
	 * escalonador na pilha da Mach e devolve o processo para dentro
	 * deste handler (o retorno do ISR termina o contexto depois).
	 */
	if(clockpreempt && up != nil && up->state == Running && anyready()
	&& windowbase() == 0){
		sched();
		/* sched() volta com spllo(); o rfe do trap.S restaura o PS
		 * do interrompido de qualquer jeito. */
	}

	if(clockirqtrace && (m->ticks % HZ) == 0){
		intrputs("\nirq: ");
		intrdecputs(clockirqs);
		intrputs(" t=");
		intrdecputs(m->ticks);
		if(clocklost)
			intrputs(" lost");
		intrputs("\n");
	}
}

/* ------------------------------------------------------------------ */
/*
 * Arma o SYSTIMER: UNIT0 a 16 MHz, COMP0 em modo periodo de 1/HZ,
 * interrupcao na linha 1 de CPU.  Roda com interrupcoes mascaradas
 * (main faz splhi), entao nada dispara antes de o kernel estar de pe.
 */
void
clockinit(void)
{
	ulong conf;

	clockps0 = intrgetps();
	m->ticks = 0;
	clockirqs = 0;
	clocklost = 0;
	clocklastcount = 0;

	/*
	 * ORDEM IMPORTA.  A matriz do S3 e' combinacional no silicio, mas o
	 * modelo do QEMU (9.2.2) so' entrega a linha quando o periferico
	 * levanta a IRQ -- ele nao reavalia quando o _MAP muda.  Se o
	 * alarme disparar antes do intrroute(), a linha nunca chega ao
	 * INTENABLE do QEMU.  Rotear/instalar o handler ANTES de armar o
	 * comparador resolve nos dois e e' a ordem que a IDF usa.
	 */
	if(intrroute(ETS_SYSTIMER0, ClockCpuInt) < 0)
		print("clock: intrroute falhou\n");
	intrenable(ClockCpuInt, clockintr, nil, 0);

	/* 1. desarma comparador e interrupcao do SYSTIMER e limpa pendente */
	conf = streg(STCONF);
	stset(STCONF, (conf | STCLK_EN | STUNIT0_WORK_EN) & ~STTARGET0_WORK_EN);
	stset(STINT_ENA, 0);
	stset(STINT_CLR, 1);

	/* 2. configura o modo periodo e aplica (comparador desarmado) */
	stset(STTARGET0_CONF, (STTICKHZ/HZ) | STPERIOD_MODE);
	stset(STCOMP0_LOAD, 1);

	/* 3. arma: primeiro o comparador, depois a interrupcao dele */
	stset(STCONF, conf | STCLK_EN | STUNIT0_WORK_EN | STTARGET0_WORK_EN);
	stset(STINT_ENA, 1);

	clocklastcount = stread() / (STTICKHZ/HZ);
	clockok = 1;

#ifdef IRQTEST
	clockirqtrace = 1;
#endif
#ifdef CLOCKPREEMPT
	clockpreempt = 1;
#endif
}

void
clockcheck(void)
{
}

/*
 * Controle por /dev/i2cctl (devsensors.c):
 *   echo irq on    liga o `irq: N' no console (uma linha por segundo)
 *   echo irq off   desliga
 *   echo irq stats resumo do tick/interrupcao
 */
void
clocksettrace(int on)
{
	clockirqtrace = on;
	print("clock: traco de irq %s\n", on ? "ligado" : "desligado");
}

char*
clockstatstr(char *buf, int n)
{
	snprint(buf, n, "clock: ticks=%lud irqs=%lud lost=%lud preempt=%d "
		"trace=%d ps=%p intenable=%p pending=%p spurious=%lud stuck=%lud\n",
		m->ticks, clockirqs, clocklost, clockpreempt, clockirqtrace,
		clockps0, intrgetenable(), intrgetpending(), intrspurious, intrstuck);
	return buf;
}

/*
 * Diagnostico do caminho da interrupcao (roda com o kernel mascarado, no
 * boot): espera dois periodos e mostra se o SYSTIMER levantou o pendente,
 * se ele chegou ao INTENABLE e em que linha da matriz ele foi roteado.
 * E' o que separa "o alarme nao dispara" de "o vetor/dispatcher nao roda".
 */
void
clockdiag(void)
{
	ulong t0, t1;

	t0 = clockus();
	delay(3*(1000/HZ) + 5);
	t1 = clockus();
	print("clockdiag: %lud us (esperado ~%lud) st_st=%p ena=%p route=%d "
		"intr=%p intenable=%p ticks=%lud intsw=%p\n",
		t1 - t0, 3*(1000/HZ)*1000 + 5000,
		streg(STINT_ST), streg(STINT_ENA), intrgetroute(ETS_SYSTIMER0),
		intrgetpending(), intrgetenable(), m->ticks, intrswtest(2));
}

void
setdiv(ulong base, int off, int mhz, int core)
{
	ulong v;
	int div;

	div = core/mhz;
	if(div < 1)
		div = 1;
	if(div == 1)
		v = CLK_EQU_SYSCLK;
	else
		v = ((ulong)(div-1)<<CLKCNT_N_S) |
		    ((ulong)(div/2 - 1)<<CLKCNT_H_S) |
		    ((ulong)(div-1)<<CLKCNT_L_S);
	*(volatile ulong*)(base+off) = v;
}

/*
 * Troca a frequencia da CPU entre 80 e 160 MHz (os dois unicos valores que
 * este port suporta).  O MSPI (SPI0/1, onde vivem flash e PSRAM) tem clock
 * proprio, selecionado por SPI_MEM_CORE_CLK_SEL a partir da PLL -- NAO
 * segue a CPU (ver spimem_flash_ll_get_source_freq_mhz na IDF).  Entao nao
 * se mexe nele: flash continua em 80 MHz e PSRAM em 40, e a troca pode ser
 * feita com o codigo rodando do IROM.
 *
 * O que a IDF faz a mais para 160 MHz: abre os LDO slaves
 * (RTC_CNTL_SLAVE_PD = 0x7>>2) e, so' para 240, mexe nos dbias analogicos
 * via REGI2C (por isso 240 fica de fora).  O APB continua em 80 MHz, entao
 * o UART nao muda; delay()/microdelay() se reescalam por clockmhz.
 *
 * Round 83: virou BIDIRECIONAL porque o perfil de energia "economico" tem
 * que descer para 80 MHz de verdade (antes so' subia, e a imagem saia com
 * `CPUMHZ=1`, que caia no `mhz != 160` e nao fazia nada -- o silicio
 * rodava a 80 com o knob "ligado").  O seletor de periodo e' o
 * CPU_PERIOD_SEL: 0 = PLL/6 = 80 MHz, 1 = PLL/3 = 160 MHz (o PLL e' 480
 * MHz); o divisor fracionario de 80 MHz fica no valor de boot, que o
 * clockdump mostra (`period=0`).  SOC_CLK e LDO ficam abertos nas duas
 * frequencias -- descer nao desliga nada, so' troca o divisor.
 */
void
cpuset(int mhz)
{
	volatile ulong *per, *sys, *rtc;
	ulong v, sel;
	int old;

	if(mhz != 160 && mhz != 80)
		return;
	if(clockmhz == mhz)
		return;
	per = (volatile ulong*)(SYSTEMBASE+CPU_PER_CONF);
	sys = (volatile ulong*)(SYSTEMBASE+SYSCLK_CONF);
	rtc = (volatile ulong*)(RTCBASE+RTC_DATE);	/* LDO slaves [18:13] */
	if(mhz == 160){
		v = *rtc;
		*rtc = (v & ~(0x3FUL<<13)) | (1UL<<13);
	}
	*sys = (*sys & ~(3UL<<10)) | (1UL<<10);		/* SOC_CLK = PLL */
	sel = (mhz == 160) ? 1 : 0;			/* PLL/3 ou PLL/6 */
	old = clockmhz;
	*per = (*per & ~3UL) | sel;
	clockmhz = mhz;
	print("cpu: %d -> %d MHz (period=%lud, LDO=%lud, MSPI intocado)\n",
		old, mhz, sel, (*rtc >> 13) & 0x3F);
}

/*
 * Diagnostico do clock (so' leitura): quanto a CPU esta' rodando, de onde
 * vem o SOC_CLK e em que ritmo ficaram flash e PSRAM.  Serve para decidir
 * se vale subir a CPU (cpuset) e para conferir que o MSPI nao mudou de
 * ritmo junto.
 */
void
clockdump(void)
{
	ulong per, sys, mspi, s0clk, s0sclk, s1clk;
	static char *src[] = { "xtal", "pll", "rcfast", "?" };
	int mhz;

	per = *(volatile ulong*)(SYSTEMBASE+CPU_PER_CONF);
	sys = *(volatile ulong*)(SYSTEMBASE+SYSCLK_CONF);
	mspi = *(volatile ulong*)(SPI0BASE+MSPI_CORE_CLK_SEL) & 3;
	s0clk = *(volatile ulong*)(SPI0BASE+MSPI_CLOCK);
	s0sclk = *(volatile ulong*)(SPI0BASE+MSPI_SRAMCLK);
	s1clk = *(volatile ulong*)(SPI1BASE+MSPI_CLOCK);
	mhz = clockmhz;
	print("cpu: %d MHz clksel=%s period=%lud mspi_core=%lud MHz "
		"spi0clk=%lud spi0sclk=%lud spi1clk=%lud (ldo=%lud)\n",
		mhz, src[(sys>>10)&3], per&3,
		(mspi == 0) ? 80 : (mspi == 1) ? 120 : (mspi == 2) ? 160 : 240,
		s0clk, s0sclk, s1clk,
		(*(volatile ulong*)(0x60008000+0x1FC) >> 13) & 0x3F);
	print("clock: ps=%p (INTLEVEL=%lud EXCM=%d WOE=%d UM=%d) "
		"%s HZ=%d int=%d systimer ps=%p\n",
		clockps0, clockps0&0xf, (clockps0>>4)&1, (clockps0>>18)&1,
		(clockps0>>5)&1, clockok ? "ok" : "off", HZ, ClockCpuInt,
		streg(STCONF));
}

/*
 * delay(1) = 1 ms de verdade.  A calibracao veio do proprio silicio
 * (round 63): com 20.000 voltas o laco custava 3,75 ms a 80 MHz (0,1875 us
 * por volta, ~15 ciclos), entao "50 unidades" de reset eram 190 ms e as
 * 150 voltas do silencio do epd eram 1,5 s.  5.333 voltas por ms.
 * O microdelay fica como estava (3,75 us por unidade): e' o ritmo em que a
 * I2C do touch/sensores foi validada; recalibrar e' assunto de outro round.
 */
void
delay(int ms)
{
	volatile int i;
	int n;

	n = 5333*clockmhz/80;
	while(ms-- > 0)
		for(i = 0; i < n; i++)
			;
}

void
microdelay(int us)
{
	volatile int i;
	int n;

	n = 20*clockmhz/80;
	while(us-- > 0)
		for(i = 0; i < n; i++)
			;
}

/*
 * Uptime do kernel em ms: e' o que o /dev/power (perfil de energia) e a
 * ficha 09 mostram como "ligado ha".  Vem dos ticks do relogio (HZ), nao
 * do RTC: o RTC e' hora de parede (pode ser acertado) e o uptime nao.
 * Depois de ~49 dias o contador de ticks ainda cabe num ulong (10 ms x
 * 4294967296 = 1,3 ano), entao nao ha' wrap no uso real.
 */
ulong
clockuptimems(void)
{
	return (ulong)m->ticks * (ulong)MS2HZ;
}
