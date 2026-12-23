/*
 * Energia do Seeed reTerminal Sticky: o latch de power-up (U3) e o
 * botao Power/AI (GPIO4).
 *
 * De onde vem isto: o esquematico oficial (reTerminal Sticky, KiCad,
 * Rev 01 de 2026-06-05), folha 6/10 "Power.kicad_sch", bloco "Power up
 * latch" / "Button power up/Power hold":
 *
 *     U3 74AHC1G79GW (flip-flop D, VCC = VDD_3V3 via D27)
 *       pino 1  D   <- PWR_HOLD  <- GPIO45 (ESP32-S3)
 *       pino 2  CP  <- PWR_LOCK  <- GPIO46 (ESP32-S3), R17 1M para GND
 *       pino 3  GND
 *       pino 4  Q   -> gate do Q7 (LN237N3T5G, N-MOS com R6 100K para
 *                      GND) -> gate do Q2 (LP0404N3T5G, P-MOS, source em
 *                      VSYS) -> D5 -> PWR_EN do TPS631000
 *       pino 5  VCC = VDD_3V3
 *
 * A folha 5 (SCH_TOP) confirma as nets: PWR_BUTTON -> GPIO4,
 * PWR_HOLD -> GPIO45, PWR_LOCK -> GPIO46.
 *
 *     Function Table do esquematico: na borda de subida do CP, Q = D;
 *     com CP em 0, Q segura (Q0).
 *
 * Ou seja: Q=1 mantem o trilho de 3,3 V ligado depois de soltar o
 * botao; Q=0 desliga.
 *
 * A segunda fonte e' o manifest do solar_os para esta placa
 * (boards/manifests/seeed_reterminal_sticky.toml):
 *
 *     SOLAR_OS_BOARD_POWER_LATCH_PINS = '{GPIO_NUM_45, GPIO_NUM_46}'
 *     SOLAR_OS_BOARD_BOOT_OUTPUTS     = '{{.pin = GPIO_NUM_45, .level = 1},
 *                                         {.pin = GPIO_NUM_46, .level = 1}, ...}'
 *
 * e o board_power_off() de src/services/solar_os_board_boot.c.
 *
 * ---------------------------------------------------------------------
 * Round 73 (feedback do silicio): o round 72 armava o latch pelo
 * i2cpinconf() do i2c.c (so' IO_MUX + GPIO_ENABLE) e o aparelho NAO
 * segurava o trilho na bateria, embora o readback dissesse 1.  Agora a
 * configuracao do pad e' explicita e completa, porque escrever em
 * GPIO_OUT_W1TS/GPIO_ENABLE_W1TS nao basta:
 *
 *   - GPIO_FUNCn_OUT_SEL_CFG = 256 (SIG_GPIO_OUT): sem isso a saida do
 *     pad vem de um sinal do GPIO matrix, nao do registrador de saida;
 *   - GPIO_PINn_REG.PAD_DRIVER = 0 (push-pull): se estiver em 1
 *     (open-drain), "1" solta o pad em vez de dirigir 1;
 *   - IO_MUX: MCU_SEL = GPIO (1), FUN_DRV = 3, FUN_IE + FUN_PU;
 *   - o valor vai para o latch ANTES de GPIO_ENABLE_W1TS, para nao sair
 *     um pulso baixo na habilitacao.
 *
 * Alem disso o arme virou uma funcao com estrategias (powerarm(mode)),
 * para testar no silicio sem recompilar:
 *
 *   0  A:  D=45=1, CP=46 0->1            (o do round 72, explicito)
 *   1  B:  invertido (D=46, CP=45)        (se as nets estiverem trocadas)
 *   2  C:  D=45=1, CP=46 1->0->1          (borda dupla, caso o CP ja'
 *                                          estivesse alto no boot)
 *   3  D:  A + GPIO39=0 (EN_BAT_CHGn, como o solar_os: habilita carga)
 *   4  E:  A com duas bordas no CP (5 ms entre elas)
 *
 * Cuidado: GPIO40 (CHARGE_STATE) e' *entrada* (saida do bloco Power) --
 * nao pode ser dirigido; por isso nao ha' modo que o toque.
 *
 * O pad continua legivel (FUN_IE ligado) para o powerstatus() mostrar
 * o nivel de verdade e o padtest() provar que o pino dirige.
 *
 * Por que a sequencia roda no comeco do main() e nao depois: o usuario
 * liga na bateria segurando o Power; o ROM + bootloader gastam ~200 ms
 * e o latch tem que ser assumido antes dele soltar o botao.  Por isso
 * powerhold() nao usa delay() (o clock.c ainda nao rodou) nem print()
 * (o console ainda nao existe): so' os registradores do GPIO.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

enum {
	PHOLD		= BOARD_PWR_HOLD,	/* U3 pino 1 (D)  -- net PWR_HOLD */
	PLOCK		= BOARD_PWR_LOCK,	/* U3 pino 2 (CP) -- net PWR_LOCK, R17 1M para GND */
	PBUTTON		= BOARD_PWR_BUTTON,	/* Power/AI, ativo baixo (net PWR_BUTTON) */
	PCHGEN		= BOARD_CHG_EN,	/* EN_BAT_CHGn (boot output do solar_os) */

	/*
	 * panico: Power segurado por 10 s (depois de soltar uma vez)
	 * desliga.  Era 4 s, o mesmo tempo do menu de energia (buttons.c
	 * HOLDMS, /dev/powerkey): na bateria o aparelho desligava antes de
	 * o menu chegar ao vidro, e o e-ink ficava com a tela de antes, como
	 * se nada tivesse acontecido.
	 */
	PANICMS		= 10000,
	BOOTGRACEMS	= 5000,	/* ignora o aperto que veio do boot */
	POLLMS		= 100,

	/* espera curta sem clock.c: ~1 us por unidade no olho (80 MHz) */
	SPINUS		= 40,

	/* GPIO / IO_MUX (ver soc/esp32s3/register/soc/{gpio,iomux}_reg.h) */
	REGGPIO		= 0x60004000,
	REGIOMUX	= 0x60009000,
	GOUT_W1TS	= 0x08,
	GOUT_W1TC	= 0x0C,
	GOUT1		= 0x10,
	GOUT1_W1TS	= 0x14,
	GOUT1_W1TC	= 0x18,
	GEN_W1TS	= 0x24,
	GEN1_W1TS	= 0x30,
	GSTRAP		= 0x38,
	GIN		= 0x3C,
	GIN1		= 0x40,
	GOUTSEL		= 0x554,	/* + 4*pino: GPIO_FUNCn_OUT_SEL_CFG */
	GPIN		= 0x74,		/* + 4*pino: GPIO_PINn_REG */
	PADDRIVER	= 1<<2,
	SIGGPIOOUT	= 256,		/* SIG_GPIO_OUT_IDX */

	IOMUXREG	= 4,		/* + 4*pino */
	IFUN_PD		= 1<<7,
	IFUN_PU		= 1<<8,
	IFUN_IE		= 1<<9,
	IFUN_DRV_S	= 10,
	IMCU_SEL_S	= 12,
	IFUNC_GPIO	= 1,
};

/* acesso cru aos registradores, para o dump e para o padout() */
#define	RG(r)	(*(volatile ulong*)(REGGPIO + (r)))
#define	IM(p)	(*(volatile ulong*)(REGIOMUX + IOMUXREG + 4*(p)))
#define	GINOF(p)	((p) < 32 ? GIN : GIN1)

/* estrategia de arme no boot (make image POWERMODE=N); ver powerarm() */
#ifndef POWERMODE
#define	POWERMODE	0
#endif

static int	latchdone;	/* powerhold() rodou */
static int	latchmode;	/* estrategia usada (ver powerarm) */
static int	powerdowning;	/* ja' pediu shutdown (nao repete) */
static int	keeper;		/* re-arme periodico do latch (ver powerkproc) */
static int	beepbeat;	/* tique no buzzer a cada 2 s (teste sem UART) */

enum {
	KEEPEREVERY	= 5,	/* a cada 5 polls de 100 ms = 500 ms */
};

/*
 * Espera curta sem delay(): roda antes do clockinit, onde delay() ainda
 * nao tem base de tempo.  O flip-flop precisa de nanossegundos; dezenas
 * de microssegundos sao folga de sobra.
 */
static void
spin(int n)
{
	volatile int i;

	while(n-- > 0)
		for(i = 0; i < SPINUS; i++)
			;
}

/*
 * Configura o pad como saida GPIO push-pull e deixa o nivel pedido.
 * Explicito de proposito (ver o cabecalho): OUT_SEL, PAD_DRIVER, IO_MUX
 * e so' entao GPIO_ENABLE.  O pad fica com o buffer de entrada ligado e
 * pull-up, para o readback do powerstatus()/i2cctl power valer.
 */
static void
padout(int pin, int level)
{
	volatile ulong *mux;
	ulong v;
	int bit;

	bit = pin & 31;
	mux = (volatile ulong*)(REGIOMUX + IOMUXREG + 4*pin);

	/* 1) valor no latch de saida ANTES de habilitar o driver */
	if(level)
		RG(pin < 32 ? GOUT_W1TS : GOUT1_W1TS) = 1UL<<bit;
	else
		RG(pin < 32 ? GOUT_W1TC : GOUT1_W1TC) = 1UL<<bit;

	/* 2) push-pull (PAD_DRIVER = 0) */
	RG(GPIN + 4*pin) &= ~(ulong)PADDRIVER;

	/* 3) a saida do pad vem do GPIO simples, nao de um sinal do matrix */
	RG(GOUTSEL + 4*pin) = SIGGPIOOUT;

	/* 4) IO_MUX: funcao GPIO, drive 3, entrada + pull-up */
	v = *mux;
	v &= ~(7UL<<IMCU_SEL_S);
	v |= (ulong)IFUNC_GPIO<<IMCU_SEL_S;
	v &= ~(3UL<<IFUN_DRV_S);
	v |= 3UL<<IFUN_DRV_S;
	v &= ~(ulong)(IFUN_IE|IFUN_PU|IFUN_PD);
	v |= IFUN_IE|IFUN_PU;
	*mux = v;

	/* 5) habilita o driver de saida */
	RG(pin < 32 ? GEN_W1TS : GEN1_W1TS) = 1UL<<bit;
}

/* solta o pad (entrada, sem pull): usado no holdtest() */
static void
padin(int pin)
{
	volatile ulong *mux;
	ulong v;

	mux = (volatile ulong*)(REGIOMUX + IOMUXREG + 4*pin);
	v = *mux;
	v &= ~(7UL<<IMCU_SEL_S);
	v |= (ulong)IFUNC_GPIO<<IMCU_SEL_S;
	v &= ~(ulong)(IFUN_IE|IFUN_PU|IFUN_PD);
	v |= IFUN_IE;
	*mux = v;
	/* desabilita o driver: GEN_W1TC */
	RG(pin < 32 ? 0x28 : 0x34) = 1UL<<(pin & 31);
}

/*
 * Arma o latch.  mode escolhe a estrategia (ver o cabecalho).  Devolve
 * 0 se rodou.
 */
int
powerarm(int mode)
{
	switch(mode){
	case 1:	/* B: as nets trocadas (D=46, CP=45) */
		padout(PLOCK, 1);	/* D = 46 = 1 */
		spin(20);
		padout(PHOLD, 0);	/* CP = 45 = 0 */
		spin(20);
		padout(PHOLD, 1);	/* borda */
		break;
	case 2:	/* C: CP 1 -> 0 -> 1 (borda dupla) */
		padout(PHOLD, 1);
		spin(20);
		padout(PLOCK, 1);
		spin(20);
		padout(PLOCK, 0);
		spin(20);
		padout(PLOCK, 1);
		break;
	case 3:	/* D: A + EN_BAT_CHGn = 0 (habilita carga, como o solar_os) */
		padout(PHOLD, 1);
		spin(20);
		padout(PLOCK, 0);
		spin(20);
		padout(PLOCK, 1);
		padout(PCHGEN, 0);
		break;
	case 4:	/* E: duas bordas no CP, ~5 ms de espacamento */
		padout(PHOLD, 1);
		spin(20);
		padout(PLOCK, 0);
		spin(2000);
		padout(PLOCK, 1);
		spin(2000);
		padout(PLOCK, 0);
		spin(2000);
		padout(PLOCK, 1);
		break;
	case 5:	/* F: polaridade invertida (D=0, CP 0->1) */
		padout(PHOLD, 0);
		spin(20);
		padout(PLOCK, 0);
		spin(20);
		padout(PLOCK, 1);
		break;
	default:	/* A: o caso do esquematico */
		mode = 0;
		padout(PHOLD, 1);	/* D = 1 primeiro */
		spin(20);
		padout(PLOCK, 0);	/* CP = 0 (repouso do R17) */
		spin(20);
		padout(PLOCK, 1);	/* borda de subida: Q = 1 */
		break;
	}
	latchmode = mode;
	latchdone = 1;
	return 0;
}

static int	chargeon;

/* EN_BAT_CHGn = 0 enables the charger */
void
chargeenable(int on)
{
	chargeon = on != 0;
	padout(PCHGEN, on ? 0 : 1);
}

int
chargeenabled(void)
{
	return chargeon;
}

/*
 * Assume o latch.  Primeira coisa do main(), antes de qualquer init
 * longo (PSRAM, epd, touch, console).  Sem isso o aparelho desliga ao
 * soltar o Power na bateria.
 */
void
powerhold(void)
{
	powerarm(POWERMODE);
	keeper = 1;

	/*
	 * Battery charging: EN_BAT_CHGn (GPIO39) is active low and nothing
	 * drove it, so the charger stayed off on the cable (the gauge read
	 * 1058 mA charging right after reset, then 0 mA idle at 10 %).  The
	 * factory firmware (solar_os) drives it low at boot; so do we, in
	 * every latch mode.  `charge off` in /dev/i2cctl turns it off.
	 */
	chargeenable(1);

	/* o Power (GPIO4) ja' fica pronto como entrada com pull-up */
	i2cpinconf(PBUTTON, 1, 1);
	spin(20);
}

int
powerheld(void)
{
	return latchdone;
}

/*
 * Desliga de verdade: D = 0 e uma borda de subida no CP -> Q = 0 ->
 * Q7 corta -> Q2 corta -> PWR_EN cai -> o TPS631000 desliga o VDD_3V3
 * (e o proprio U3, que e' alimentado por ele).  Se o trilho nao cair
 * (USB plugado, por exemplo), rearma e devolve -1.
 */
int
powerdown(void)
{
	int i;

	if(!latchdone || powerdowning)
		return -1;
	powerdowning = 1;
	keeper = 0;			/* para o re-arme periodico */
	print("power: powering off (PWR_HOLD=0, PWR_LOCK 0->1 -> Q=0)\n");

	padout(PHOLD, 0);		/* D = 0 */
	spin(20);
	padout(PLOCK, 0);		/* CP = 0 */
	spin(20);
	padout(PLOCK, 1);		/* borda: amostra D=0 -> Q=0 */

	/*
	 * O trilho cai em milissegundos; o laco abaixo so' termina se ele
	 * NAO cair (USB, ou a sequencia nao funcionou).  Nao pode ser um
	 * `for(;;)`: sem trilho nao ha' o que imprimir, e com trilho o
	 * sistema tem que continuar vivo.
	 */
	for(i = 0; i < 200; i++){
		delay(10);
		sched();
	}
	/*
	 * Nao caiu (USB segurando pelo D2): o Q ficou em 0 e o latch nao
	 * esta' mais segurando.  Rearma, senao o aparelho morreria no
	 * instante em que o cabo fosse removido.
	 */
	print("power: the rail did not drop (USB plugged in?); rearming the latch\n");
	powerarm(latchmode);
	powerdowning = 0;
	return -1;
}

/*
 * The battery is empty (bqbeat, by batcritical): turn off in order, before
 * the cell's protection cuts the power in the middle of something.
 *
 *	the window system says so on the screen, which keeps it without power;
 *	the microphone, the radios, the touch and the panel stop (sleep.c),
 *	the panel after the refresh under way;
 *	a flash operation under way ends, and no other starts;
 *	the gauge is read once more: the cable may have come;
 *	powerdown().
 *
 * If the power stays (the cable, or QEMU), everything comes back, and the
 * next try needs its readings again, BATRETRYMS later.
 *
 * /data needs no flush: each write is in the flash when it returns.
 */
enum {
	BATSCREENMS	= 5000,		/* for the notice to reach the glass */
	BATRETRYMS	= 5*60*1000,
};
static int	batlimit = BatCritMv;	/* 0 = never (batoff off) */
static int	batoffing;
static int	batn;
static ulong	batretry;		/* ticks ms of the last try that failed */

static void
batoffproc(void*)
{
	Bq27220 b;
	int down;

	powerkeypost("battery\n");
	tsleep(&up->sleep, return0, nil, BATSCREENMS);
	if(waserror())
		print("power: battery: a device did not stop: %s\n", up->env->errstr);
	else{
		devsquiet();
		poperror();
		flashquiet(1);
		down = 0;
		if(bq27220read(&b) == 0 && strcmp(b.charge, "discharging") != 0)
			print("power: battery: charging now, staying on\n");
		else
			down = powerdown();
		/* still here */
		flashquiet(0);
		devsresume();
		if(down < 0)
			print("power: battery: the power did not go\n");
	}
	powerkeypost("batteryok\n");
	batretry = TK2MS(MACHP(0)->ticks);
	batn = 0;
	batoffing = 0;
	pexit("", 0);
}

/*
 * A reading of the gauge, from bqbeat(): returns how many critical ones
 * there were in a row, 0 when all is well.
 */
int
batreading(Bq27220 *b)
{
	int crit;

	if(batoffing)
		return batn;
	if(batretry != 0 && TK2MS(MACHP(0)->ticks) - batretry < BATRETRYMS)
		return 0;
	batretry = 0;
	crit = batcritical(&batn, batlimit, strcmp(b->charge, "discharging") == 0, b->mv, b->pct);
	if(batn > 0)
		print("power: battery critical: %dmV %d%% (%d of %d)\n", b->mv, b->pct, batn, BatCritN);
	if(crit){
		batoffing = 1;
		if(!kproctry("batoff", batoffproc, nil, 0))
			batoffing = 0;		/* the next reading tries again */
	}
	return batn;
}

/* /dev/i2cctl: batoff <mV>|off */
int
batoffctl(char *s)
{
	int mv;

	if(strcmp(s, "off") == 0)
		mv = 0;
	else{
		mv = strtol(s, nil, 0);
		if(mv < 3000 || mv > 3600)
			return -1;
	}
	batlimit = mv;
	batn = 0;
	batretry = 0;
	return 0;
}

/*
 * Dump cru dos registradores dos dois pads (diagnostico do silicio,
 * round 73).  Mostra o que o hardware realmente tem: IO_MUX, ENABLE1,
 * OUT1, IN1, OUT_SEL e PAD_DRIVER de cada pino, mais o GPIO_STRAP (os
 * valores de strapping lidos no reset).
 */
void
powerdump(void)
{
	int p;

	print("power: mode=%d latch=%s\n", latchmode, latchdone ? "taken" : "NO");
	print("power: gpio out1=%8.8ux en1=%8.8ux in1=%8.8ux strap=%8.8ux\n",
		(ulong)RG(GOUT1), (ulong)RG(0x2C), (ulong)RG(GIN1), (ulong)RG(GSTRAP));
	for(p = 0; p < 2; p++){
		int pin = p ? PLOCK : PHOLD;
		ulong pinreg = RG(GPIN + 4*pin);

		print("power: gpio%d iomux=%8.8ux outfsel=%8.8ux pinreg=%8.8ux (pad_driver=%d) in=%d out=%d en=%d\n",
			pin, (ulong)IM(pin), (ulong)RG(GOUTSEL + 4*pin), pinreg,
			(int)((pinreg & PADDRIVER) != 0),
			(int)((RG(GINOF(pin)) >> (pin & 31)) & 1),
			(int)((RG(GOUT1) >> (pin & 31)) & 1),
			(int)((RG(0x2C) >> (pin & 31)) & 1));
	}
}

/*
 * Prova de que o pad dirige (round 73): poe 0, le' o IN, poe 1, le' o
 * IN.  Se o IN seguir o OUT, o pad esta' dirigindo de verdade (e nao
 * solto com pull-up).  Deixa os dois em 1 no fim e rearma o latch.
 */
void
padtest(void)
{
	int i, lo, hi;

	print("power: padtest (IN must follow OUT)\n");
	for(i = 0; i < 2; i++){
		int pin = i ? PLOCK : PHOLD;

		padout(pin, 0);
		spin(50);
		delay(1);
		lo = (RG(GINOF(pin)) >> (pin & 31)) & 1;
		padout(pin, 1);
		spin(50);
		delay(1);
		hi = (RG(GINOF(pin)) >> (pin & 31)) & 1;
		print("power: gpio%d out=0 -> in=%d ; out=1 -> in=%d %s\n",
			pin, lo, hi,
			(lo == 0 && hi == 1) ? "DRIVES" : "DOES NOT DRIVE (pad floating!)");
	}
	powerarm(latchmode);
	print("power: padtest done; latch rearmed in mode %d\n", latchmode);
}

/*
 * Solta os dois pads (Hi-Z).  Se o latch estiver armado, quem segura o
 * trilho dali em diante e' o U3 (Q=1), nao o ESP32 -- e' o teste que
 * separa "o pad esta' segurando" de "o flip-flop esta' segurando".
 * CUIDADO: se o U3 nao estiver segurando, o aparelho desliga.
 */
int
holdtest(void)
{
	print("power: holdtest: releasing GPIO45/46 (only U3 is left)\n");
	padin(PHOLD);
	padin(PLOCK);
	/* se chegar aqui depois de 2 s, o U3 esta' segurando */
	delay(2000);
	sched();
	print("power: holdtest: survived 2 s without the pads -> U3 HOLDS (Q=1)\n");
	/* devolve os pads ao estado armado */
	powerarm(latchmode);
	return 0;
}

/*
 * Botao Power: panico.  Segurar 10 s desliga de verdade (o usuario pediu
 * um caminho de emergencia caso o latch nao esteja segurando).  Duas
 * travas para nao desligar sozinho no boot:
 *
 *   - os primeiros 5 s sao de graca (o usuario ainda esta' segurando o
 *     botao que ligou o aparelho);
 *   - so' conta depois de ver o botao SOLTO uma vez (release), entao o
 *     aperto do boot nunca vira shutdown.
 *
 * Custo: um kproc que acorda a cada 100 ms (delay + sched), o mesmo
 * padrao do resto do port.
 */
void
powerkproc(void *arg)
{
	int i, n, released, beat;

	USED(arg);
	beat = 0;
	for(i = 0; i < BOOTGRACEMS/POLLMS; i++){
		tsleep(&up->sleep, return0, nil, POLLMS);
	}
	released = 0;
	n = 0;
	i = 0;
	for(;;){
		tsleep(&up->sleep, return0, nil, POLLMS);
		/*
		 * Keeper: rearma o latch a cada 500 ms.  E' idempotente (D=1 e
		 * uma borda de CP) e cobre o caso de o U3 perder o estado num
		 * glitch do trilho (ex.: a troca VBUS -> bateria) enquanto o
		 * ESP32 continua vivo.  Para no powerdown().
		 */
		if(keeper && !powerdowning && ++i >= KEEPEREVERY){
			i = 0;
			powerarm(latchmode);
		}
		/*
		 * Tique de 2 s no buzzer: e' o unico sinal de vida quando o
		 * aparelho esta' na bateria (sem UART).  "echo beepbeat on >
		 * /dev/i2cctl" antes de desconectar o cabo.
		 */
		if(beepbeat && ++beat >= 20){
			beat = 0;
			beep(2000, 15);
		}
		if(i2cpinread(PBUTTON)){
			if(n >= PANICMS/POLLMS)
				print("power: Power held %d ms, released (not powering off)\n",
					n*POLLMS);
			n = 0;
			released = 1;
			continue;
		}
		if(!released)
			continue;	/* aperto que veio do boot */
		if(++n < PANICMS/POLLMS)
			continue;
		print("power: Power held %d ms: powering off (panic)\n", PANICMS);
		powerdown();
		/* se nao caiu (USB), nao repete: fica quieto ate' o proximo boot */
		for(;;){
			tsleep(&up->sleep, return0, nil, 1000);
		}
	}
}

void
powerbeep(int on)
{
	beepbeat = on;
	print("power: beepbeat %s (2 s tick on the buzzer)\n", on ? "on" : "off");
}

/*
 * Estado para o console (e para o /dev/i2cctl): o latch foi assumido?
 * Qual a estrategia?  Qual o nivel dos pinos?
 */
void
powerstatus(void)
{
	print("power: latch=%s mode=%d keeper=%d PWR_HOLD(gpio%d)=%d PWR_LOCK(gpio%d)=%d Power(gpio%d)=%d charge=%s EN_BAT_CHGn(gpio%d)=%d\n",
		latchdone ? "taken" : "NO", latchmode, keeper,
		PHOLD, i2cpinread(PHOLD), PLOCK, i2cpinread(PLOCK),
		PBUTTON, i2cpinread(PBUTTON),
		chargeon ? "on" : "off", PCHGEN, i2cpinread(PCHGEN));
}
