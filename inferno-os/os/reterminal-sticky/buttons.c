/*
 * Os tres botoes fisicos do reTerminal Sticky e o device #B.
 *
 * Hardware (esquematico da Seeed, rev 01 de 2026-06-05, folhas
 * "Power" e "Peripherals", e o "Hardware Overview" do wiki):
 *
 *   GPIO4  Power/AI  K3  -> circuito "Button power up/Power hold" + PWR_BUTTON
 *   GPIO5  Up        K1
 *   GPIO6  Down      K2
 *
 * Os tres sao **ativos em nivel baixo**: a tecla fecha o pino no GND e
 * ha' um pull-up externo de 10K para VDD_3V3 (R9 no Power, R60 no Up,
 * R62 no Down).  O Power tem ainda um diodo Schottky em serie (D4,
 * LRB520S-30T1G, Vf ~0,3 V) e um ESD (D3) no no' da tecla; o Up e o
 * Down tem 100 nF para o GND (C47/C49), ou seja um RC de 1 ms com o
 * pull-up -- o Power nao tem esse capacitor.  Nao ha' debounce de
 * hardware de verdade em nenhum deles: 1 ms de RC so' tira o repique
 * mais rapido, por isso o debounce por software abaixo e' obrigatorio.
 *
 * O pull-up interno do ESP32-S3 e' ligado por seguranca (o externo de
 * 10K e' o principal; em paralelo nao muda o nivel).  No QEMU o
 * GPIO_IN nao tem o pull-up da placa e le' 0 nos tres pinos; o init
 * detecta "os tres presos em 0" e desliga o driver -- nenhum kproc e'
 * criado e o boot segue.  E' o mesmo contrato dos outros drivers deste
 * port (touch/epd/sensores): sem o hardware, nada quebra.
 *
 * ATENCAO: o Power nao e' so' um GPIO.  O mesmo no' da tecla alimenta o
 * circuito de power-up e o latch 74AHC1G79 (U3), cujo D e' PWR_HOLD
 * (GPIO45) e cujo CP e' PWR_LOCK (GPIO46).  Este driver NAO toca em
 * GPIO45/46; se o latch nao estiver armado (firmware ainda nao dirige
 * esses dois pinos), apertar o Power pode desligar a placa quando ela
 * estiver na bateria.  Com o USB plugado o trilho VIN_5V->D2->PWR_EN
 * segura a alimentacao e mascara o problema.  Ver docs/port-plan.md
 * §63.6 antes de testar o Power no silicio.
 *
 * Mapeamento proposto (docs/ux-design.md §4.3) -- o driver NAO executa
 * acao nenhuma, so' entrega (gpio, evento); quem mapeia e' o wm:
 *
 *   4 down   menu/start (abre/fecha)      4 long  gaveta do sistema
 *   5 down   anterior / foco anterior     5 long  inicio (iconifica)
 *   5 repeat repete o "anterior"
 *   6 down   proximo / foco seguinte      6 long  tarefas (cicla janelas)
 *   6 repeat repete o "proximo"
 *
 * O mapeamento e' uma tabela em btns[] (gpio/nome/repeat) e o wm le o
 * numero do gpio; mudar de pino e' mudar a tabela, mudar de acao e'
 * mudar o switch no wm.  Nada mais no kernel depende dos numeros.
 *
 * Device #B (bind em /dev pelo kdemoproc):
 *
 *   /dev/buttons      leitura BLOQUEIA ate' haver evento (como /dev/cons)
 *                     e devolve uma ou mais linhas "<gpio> <evento>\n":
 *                       4 down   4 up   4 long
 *                       5 down   5 up   5 long   5 repeat
 *                       6 down   6 up   6 long   6 repeat
 *                     "down"/"up" sao as bordas ja' debounced; "long"
 *                     sai uma vez aos 700 ms de tecla segurada; "repeat"
 *                     sai a cada 400 ms enquanto a tecla esta' segurada,
 *                     so' no Up/Down (independente do long).
 *                     O tick do buzzer sai no "up" (release valido),
 *                     como manda o ux-design §2.2a, e nao no down.
 *   /dev/buttonsctl   escrita: "sound on|off", "tick on|off"
 *                     ("0|1" tambem vale nos dois), "debug 0|1",
 *                     "debounce <ms>", "long <ms>", "repeat <ms>",
 *                     "reset" (zera contadores).
 *   /dev/buttonsinfo  leitura: estado, niveis, contadores (uma linha);
 *                     inclui "sound N" e "tick N".
 *
 * Som: o global `sound` nasce em 0 -- o apito de release e' **desligado
 * por padrao** (pedido do usuario: a botoeira nao pia sozinha).  O tick
 * so' toca com sound==1 && tick==1; `sound on` liga na hora, sem
 * reiniciar, e `sound off` cala.  O estado nao e' persistido (o FS da
 * raiz e' read-only e nao ha' setor de configuracao): depois do reboot
 * volta a off, que e' o comportamento desejado.  A Mesa le'/escreve
 * este global por /dev/buttonsinfo e /dev/buttonsctl e a ficha 06
 * (SISTEMA) mostra o mesmo estado no toggle "som".
 *
 * Sem timer no kernel: o kproc usa delay(8)+sched() por amostra.  O
 * debounce e' de 3 amostras (~24 ms, o valor de 25 ms do ux-design) e
 * o tempo do long/repeat e' contado em amostras, entao ele pode
 * esticar (nunca encurtar) quando o kproc cede a CPU por mais tempo.
 *
 * Buzzer: beep(2000, 20) do buzzer.c (GPIO48), so' com `sound` e
 * `tick` ligados (os dois nascem em 1/0 -- ver o global abaixo).  Se
 * outro processo estiver apitando, beep devolve -1 e o tick e'
 * simplesmente perdido; o evento ja' foi enfileirado antes, entao o wm
 * nunca perde a acao por causa do som.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"
#include "../port/error.h"

#ifndef BUTTONSTEST
#define BUTTONSTEST	0
#endif

enum {
	Nbtn		= 3,		/* Power, Up, Down */
	NEV		= 64,		/* fila de eventos */
	EVLEN		= 16,		/* "6 repeat\n" + folga */

	SAMPLE_MS	= 10,		/* uma amostra por tique do relogio (10 ms) */
	DEBMS		= 24,		/* 3 amostras = 24 ms (ux: 25 ms) */
	LONGMS		= 700,		/* long-press do ux-design §4.3 */
	RPTMS		= 400,		/* repeticao do Up/Down */
	HOLDMS		= 4000,		/* Power held: the power menu (/dev/powerkey) */

	TICKFREQ	= 2000,		/* ack do release (ux-design §2.2a) */
	TICKMS		= 20,
};

typedef struct Btn Btn;
struct Btn {
	int	gpio;
	char	*name;
	int	repeat;		/* emite "repeat" enquanto segurado */
};

/*
 * A tabela dos tres botoes.  gpio e' o que sai no /dev/buttons; name so'
 * aparece no log e no /dev/buttonsinfo.  O Power nao repete (o long ja'
 * e' a gaveta do sistema).
 */
static Btn btns[Nbtn] = {
	{ BOARD_BTN_POWER, "power", 0 },
	{ BOARD_BTN_UP,    "up",    1 },
	{ BOARD_BTN_DOWN,  "down",  1 },
};

int	buttonsok;		/* init ok: o main.c cria o kproc */

/*
 * Global do som (pedido do usuario, round 75): 0 = desligado, o padrao.
 * O release so' apita com sound==1; o `tick` continua sendo o "permite
 * tick" separado para quem quiser silenciar so' o release sem mexer no
 * resto.  E' global (nao static) de proposito: e' o estado do sistema,
 * nao um detalhe do driver; fica em buttons.c porque o unico som
 * automatico do kernel e' o tick do release.  Ver /dev/buttonsctl.
 */
int	sound = 0;

static int	tick = 1;	/* tick no release (so' vale com sound==1) */
static int	debug;		/* print de cada evento no console */
static int	debms = DEBMS;
static int	longms = LONGMS;
static int	rptms = RPTMS;

static int	stable[Nbtn];	/* nivel debounced (1 = solto) */
static int	count[Nbtn];	/* amostras seguidas diferentes de stable */
static int	pressed[Nbtn];	/* ja' emitimos o down */
static int	longdone[Nbtn];	/* o long desta pressao ja' saiu */
static ulong	presstime[Nbtn];
static ulong	nextrep[Nbtn];
static ulong	nowms;		/* tempo do driver em ms (relogio do kernel) */

static ulong	nevents;	/* eventos enfileirados desde o boot */
static int	evreaders;	/* opens of /dev/buttons */
static int	holddone;	/* this Power press already sent "hold" */

/*
 * /dev/powerkey: what the Power key asks of the window system, one word
 * per line: "hold" (held 4 s: open the power menu) and "sleep" (a sleep
 * is due: the short press, or the autosleep; whoever reads draws its
 * sleep screen and then writes `sleep' to /dev/power).  With no reader
 * the kernel sleeps by itself, with the screen as it is.  "battery": the
 * battery is empty and the power goes in a few seconds, so say it on the
 * screen, which keeps it; "batteryok": it did not go after all.
 */
static Lock	pklk;
static Rendez	pkr;
static QLock	pkrdlk;
static char	pkbuf[4][16];
static int	pkrd, pkwr, pkn;
static int	pkreaders;

static int
pkpending(void *a)
{
	USED(a);
	return pkn > 0;
}

static void
pkpost(char *w)
{
	lock(&pklk);
	strncpy(pkbuf[pkwr], w, sizeof pkbuf[0]-1);
	pkwr = (pkwr + 1) % nelem(pkbuf);
	if(pkn >= nelem(pkbuf))
		pkrd = (pkrd + 1) % nelem(pkbuf);
	else
		pkn++;
	unlock(&pklk);
	wakeup(&pkr);
}

/* a word for whoever reads /dev/powerkey (power.c: "battery", "batteryok") */
void
powerkeypost(char *w)
{
	if(pkreaders > 0)
		pkpost(w);
}

/* sleep.c: a sleep is due; 1 if the window system takes it */
int
boardsleepdelegate(char *who)
{
	USED(who);
	if(pkreaders == 0)
		return 0;
	pkpost("sleep\n");
	return 1;
}
static ulong	npresses;	/* downs aceitos */

/*
 * Fila de eventos.  O produtor e' o kproc (emit) e o consumidor e' o
 * processo que le' /dev/buttons.  O Lock so' protege a fila; sleep() e
 * beep() ficam fora dele.  Fila cheia: o evento mais velho cai (o wm
 * pode perder eventos se ficar parado, mas nunca trava o kproc).
 */
static Lock	evlk;
static Rendez	evr;
static QLock	evrdlk;	/* one reader at a time sleeps on evr */
static char	evbuf[NEV][EVLEN];
static int	evrd, evwr, evn;

static int
evpending(void *arg)
{
	USED(arg);
	return evn > 0;
}

static void
emit(int i, char *kind)
{
	int w;

	lock(&evlk);
	w = evwr;
	snprint(evbuf[w], EVLEN, "%d %s\n", btns[i].gpio, kind);
	evwr = (w + 1) % NEV;
	if(evn >= NEV)
		evrd = (evrd + 1) % NEV;	/* cheia: derruba o mais velho */
	else
		evn++;
	nevents++;
	unlock(&evlk);
	wakeup(&evr);
	if(debug)
		print("buttons: %d %s\n", btns[i].gpio, kind);
}

static int
nstable(void)
{
	int n;

	n = (debms + SAMPLE_MS - 1) / SAMPLE_MS;
	if(n < 1)
		n = 1;
	if(n > 16)
		n = 16;
	return n;
}

#if BUTTONSTEST
/*
 * Roteiro sintetico para o QEMU (que nao tem botoeira).  Cada quadro e'
 * (mascara, numero de amostras); bit0 = Power(4), bit1 = Up(5),
 * bit2 = Down(6); bit em 1 = solto.  O roteiro exercita repique,
 * glitch curto (rejeitado), long e repeat.
 */
typedef struct Frame Frame;
struct Frame {
	int	mask;
	int	n;
};

static Frame simtab[] = {
	{ 7, 6 },				/* ocioso */
	{ 6, 1 }, { 7, 1 }, { 6, 1 }, { 7, 1 },	/* repique no Power */
	{ 6, 8 },				/* Power: down no 3o sample */
	{ 6, 112 },				/* segura ~1 s: long aos 700 ms */
	{ 7, 1 }, { 6, 1 }, { 7, 5 },		/* solta com repique: up + tick */
	{ 5, 214 },				/* Up: down, repeat x4, long, up */
	{ 7, 5 },
	{ 7, 10 }, { 3, 1 }, { 7, 10 },		/* glitch no Down: nada */
	{ 3, 12 }, { 7, 5 },			/* Down curto: down/up */
	{ 6, 12 }, { 7, 5 },			/* Power curto: down/up */
	{ 7, 100000 },				/* ocioso para sempre */
};

static int	simmask = 7;
static int	simleft;
static int	simframe;

static void
simnext(void)
{
#if BUTTONSTEST == 2
	/*
	 * Modo 2: Down curto a cada ~7 s simulados, para sempre.  Serve
	 * ao teste do global `sound': os releases antes do `echo sound
	 * on' tem que sair em silencio e os de depois tem que apitar.
	 * O tempo do kproc em QEMU e' comprimido, por isso o periodo e'
	 * grande em amostras (nao da' para ancorar no relogio real).
	 * Nao entra na imagem entregue (BUTTONSTEST nao e' definido nela).
	 */
	static int phase;
	if(simleft <= 0){
		if((phase & 1) == 0){
			simmask = 3;		/* Down pressionado */
			simleft = 12;
		}else{
			simmask = 7;		/* tudo solto */
			simleft = 900;
		}
		phase++;
	}
	simleft--;
#else
	if(simleft <= 0){
		if(simframe < (int)nelem(simtab)){
			simmask = simtab[simframe].mask;
			simleft = simtab[simframe].n;
			simframe++;
		}else{
			simmask = 7;
			simleft = 1000000;
		}
	}
	simleft--;
#endif
}
#endif

/*
 * Uma amostra: le' os tres pinos, roda o debounce e os temporizadores.
 * Chamada so' pelo kproc (e pelo teste sintetico).
 */
static void
buttonssample(void)
{
	int i, v[Nbtn], n;
	ulong held;

#if BUTTONSTEST
	simnext();
	for(i = 0; i < Nbtn; i++)
		v[i] = (simmask >> i) & 1;
#else
	/*
	 * The real clock, not SAMPLE_MS per sample: tsleep(10 ms) wakes on
	 * the next tick after at least 10 ms, so a sample took 10-20 ms
	 * and the 4 s hold of the power menu took 6-8 s on the glass.
	 */
	nowms = TK2MS(MACHP(0)->ticks);
	for(i = 0; i < Nbtn; i++)
		v[i] = i2cpinread(btns[i].gpio);
#endif

	/* bordas: o candidato tem que ficar igual por nstable() amostras */
	n = nstable();
	for(i = 0; i < Nbtn; i++){
		if(v[i] == stable[i]){
			count[i] = 0;
			continue;
		}
		if(++count[i] < n)
			continue;
		count[i] = 0;
		stable[i] = v[i];
		if(v[i] == 0){
			pressed[i] = 1;
			longdone[i] = 0;
			holddone = 0;
			presstime[i] = nowms;
			nextrep[i] = nowms + rptms;
			npresses++;
			emit(i, "down");
		}else if(pressed[i]){
			pressed[i] = 0;
			emit(i, "up");
			/*
			 * Power, short press, nobody reading /dev/buttons (the
			 * wm does not; the old vt did, for its keyboard): put
			 * the device to sleep, as on a phone.  The press that
			 * wakes it is swallowed (buttonswoke), so its release
			 * does not come back here.
			 */
			if(i == 0 && !longdone[i] && evreaders == 0)
				sleeprequest("power key");
			/* ack no release valido (ux-design §2.2a); `sound` e'
			 * o mestre: sem ele o release e' silencioso */
			if(sound && tick)
				beep(TICKFREQ, TICKMS);
		}
	}

	/* long e repeat enquanto a tecla continua debounced em 0 */
	for(i = 0; i < Nbtn; i++){
		if(!pressed[i] || stable[i] != 0)
			continue;
		held = nowms - presstime[i];
		if(!longdone[i] && held >= (ulong)longms){
			longdone[i] = 1;
			emit(i, "long");
		}
		if(i == 0 && !holddone && held >= HOLDMS){
			holddone = 1;
			if(pkreaders > 0)
				pkpost("hold\n");
		}
		/* repeticao independente do long (ux-design: 400 ms) */
		if(btns[i].repeat && (long)(nowms - nextrep[i]) >= 0){
			nextrep[i] = nowms + rptms;
			emit(i, "repeat");
		}
	}

#if BUTTONSTEST
	nowms += SAMPLE_MS;
#endif
}

/*
 * Chamado uma vez no kdemoproc, depois dos sensores.  Configura os tres
 * pads como entrada com pull-up e decide se ha' botoeira: no QEMU (e em
 * qualquer placa sem os pull-ups) os tres leem 0 e o driver se desliga.
 * Em BUTTONSTEST o kproc roda com o roteiro sintetico.
 */
int
buttonsinit(void)
{
	int i, k, v[Nbtn], all0;

	for(i = 0; i < Nbtn; i++){
		i2cpinconf(btns[i].gpio, 1, 1);
		stable[i] = i2cpinread(btns[i].gpio);
		count[i] = 0;
		pressed[i] = 0;
		longdone[i] = 0;
		v[i] = stable[i];
	}
	delay(5);
	all0 = 1;
	for(k = 0; k < 3; k++){
		for(i = 0; i < Nbtn; i++){
			v[i] = i2cpinread(btns[i].gpio);
			if(v[i])
				all0 = 0;
		}
		if(k < 2)
			delay(3);
	}
	for(i = 0; i < Nbtn; i++)
		stable[i] = v[i];

	print("buttons: gpio 4(power) 5(up) 6(down), internal pull-up, initial level %d %d %d\n",
		v[0], v[1], v[2]);
	/* o global nasce em 0: a botoeira nao apita sozinha no boot, a nao
	 * ser que /data/sound diga on (board.c, boardload, roda antes) */
	print("buttons: sound %s\n", sound ? "on (/data/sound)" : "off (default)");
#if BUTTONSTEST
	buttonsok = 1;
	debug = 1;
	for(i = 0; i < Nbtn; i++)
		stable[i] = 1;		/* o roteiro comeca solto */
	print("buttons: BUTTONSTEST -- kproc sintetico (repique, glitch, long, repeat)\n");
	USED(all0);
	return 0;
#else
	if(all0){
		buttonsok = 0;
		print("buttons: all three gpios at 0 -- no buttons (QEMU does not emulate "
			"the pull-up) or a board with no pull-up; driver off\n");
		return -1;
	}
	buttonsok = 1;
	print("buttons: debounce %d ms (%d samples of %d ms), long %d ms, repeat %d ms, tick %d Hz/%d ms\n",
		debms, nstable(), SAMPLE_MS, longms, rptms, TICKFREQ, TICKMS);
	return 0;
#endif
}

void
buttonskproc(void *arg)
{
	USED(arg);
	for(;;){
		if(up != nil)
			tsleep(&up->sleep, return0, nil, SAMPLE_MS);
		else
			delay(SAMPLE_MS);
		buttonssample();
	}
}

/*
 * ---- device #B ------------------------------------------------------
 */

enum {
	Qdir,
	Qevents,
	Qctl,
	Qinfo,
	Qpowerkey,
};

static Dirtab buttonstab[] = {
	".",		{ Qdir, 0, QTDIR },	0,	0555,
	"buttons",	{ Qevents, 0 },		0,	0444,
	"buttonsctl",	{ Qctl, 0 },		0,	0222,
	"buttonsinfo",	{ Qinfo, 0 },		0,	0444,
	"powerkey",	{ Qpowerkey, 0 },	0,	0444,
};

static void
buttonsinfo(char *buf, int n)
{
	int i, lv[Nbtn];

	for(i = 0; i < Nbtn; i++)
		lv[i] = i2cpinread(btns[i].gpio);
	snprint(buf, n,
		"ok %d test %d sound %d tick %d "
		"gpio 4(power) 5(up) 6(down) "
		"level %d %d %d stable %d %d %d "
		"debounce %d long %d repeat %d debug %d "
		"events %lud presses %lud\n",
		buttonsok, BUTTONSTEST, sound, tick,
		lv[0], lv[1], lv[2],
		stable[0], stable[1], stable[2],
		debms, longms, rptms, debug,
		nevents, npresses);
}

static int
ctlint(char *s, int *v)
{
	char *e;
	ulong x;

	while(*s == ' ' || *s == '\t')
		s++;
	x = strtoul(s, &e, 10);
	if(e == s || x > 100000)
		return -1;
	*v = x;
	return 0;
}

/*
 * "on"/"off" para o sound e o tick.  O write chega
 * do echo com \n no fim; espaco e \r tambem sao ignorados.
 */
static int
ctlonoff(char *s, int *v)
{
	int n;

	while(*s == ' ' || *s == '\t')
		s++;
	n = strlen(s);
	while(n > 0){
		char c = s[n-1];
		if(c != '\n' && c != '\r' && c != ' ' && c != '\t')
			break;
		n--;
	}
	if(n == 2 && strncmp(s, "on", 2) == 0)
		*v = 1;
	else if(n == 3 && strncmp(s, "off", 3) == 0)
		*v = 0;
	else
		return -1;
	return 0;
}

static Chan*
buttonsattach(char *spec)
{
	return devattach('B', spec);
}

static Walkqid*
buttonswalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, buttonstab, nelem(buttonstab), devgen);
}

static int
buttonsstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, buttonstab, nelem(buttonstab), devgen);
}

static Chan*
buttonsopen(Chan *c, int omode)
{
	c = devopen(c, omode, buttonstab, nelem(buttonstab), devgen);
	if((ulong)c->qid.path == Qevents)
		evreaders++;
	if((ulong)c->qid.path == Qpowerkey)
		pkreaders++;
	return c;
}

static void
buttonsclose(Chan *c)
{
	if((ulong)c->qid.path == Qevents && (c->flag & COPEN) && evreaders > 0)
		evreaders--;
	if((ulong)c->qid.path == Qpowerkey && (c->flag & COPEN) && pkreaders > 0)
		pkreaders--;
}

static long
buttonsread(Chan *c, void *a, long n, vlong off)
{
	char buf[220], *p;
	int len, tot;

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, buttonstab, nelem(buttonstab), devgen);
	case Qinfo:
		buttonsinfo(buf, sizeof buf);
		return readstr(off, a, n, buf);
	case Qevents:
		break;
	case Qpowerkey:
		qlock(&pkrdlk);
		if(waserror()){
			qunlock(&pkrdlk);
			nexterror();
		}
		sleep(&pkr, pkpending, nil);
		lock(&pklk);
		len = strlen(pkbuf[pkrd]);
		if(len > n)
			len = n;
		memmove(a, pkbuf[pkrd], len);
		pkrd = (pkrd + 1) % nelem(pkbuf);
		pkn--;
		unlock(&pklk);
		poperror();
		qunlock(&pkrdlk);
		return len;
	default:
		error(Ebadusefd);
	}

	if(!buttonsok)
		error("buttons absent");
	if(n <= 0)
		return 0;
	/* a maior linha e' "6 repeat\n" (9 bytes): abaixo disso nada cabe */
	if(n < 9)
		error("buttons: buffer too small (at least 9 bytes)");

	/*
	 * Bloqueia ate' haver evento, como /dev/cons.  O sleep() recheca o
	 * predicado, entao um emit() entre o teste e o sleep nao se perde.
	 * O laco cobre dois leitores ao mesmo tempo: um pode drenar a fila
	 * depois que o outro acordou; nesse caso volta a dormir em vez de
	 * devolver 0 (que seria EOF) ou um erro falso.
	 *
	 * Um Rendez so' aceita um processo dormindo: um segundo leitor (o
	 * `cat /dev/buttons &' no vt, que ja' le' o arquivo) dava "double
	 * sleep" e panic.  O evrdlk enfileira os leitores: o segundo espera
	 * o primeiro voltar, e cada evento vai para um deles.
	 */
	qlock(&evrdlk);
	if(waserror()){
		qunlock(&evrdlk);
		nexterror();
	}
	for(;;){
		sleep(&evr, evpending, nil);
		tot = 0;
		p = a;
		lock(&evlk);
		while(evn > 0){
			len = strlen(evbuf[evrd]);
			if(tot + len > n)
				break;
			memmove(p + tot, evbuf[evrd], len);
			tot += len;
			evrd = (evrd + 1) % NEV;
			evn--;
		}
		unlock(&evlk);
		if(tot > 0)
			break;
	}
	poperror();
	qunlock(&evrdlk);
	return tot;
}

static long
buttonswrite(Chan *c, void *va, long n, vlong off)
{
	char buf[80], *s;
	int v;

	USED(off);
	if((ulong)c->qid.path != Qctl)
		error(Ebadusefd);
	if(n >= (long)sizeof buf)
		n = sizeof buf - 1;
	memmove(buf, va, n);
	buf[n] = 0;

	s = buf;
	while(*s == ' ' || *s == '\t')
		s++;
	if(strncmp(s, "sound", 5) == 0){
		if(ctlonoff(s + 5, &v) < 0)
			error("buttonsctl: sound on|off");
		if(sound != v){
			sound = v;
			print("buttons: sound %s\n", v ? "on" : "off");
		}
	}else if(strncmp(s, "tick", 4) == 0){
		if(ctlonoff(s + 4, &v) < 0)
			error("buttonsctl: tick on|off");
		tick = v;
	}else if(strncmp(s, "debug", 5) == 0){
		if(ctlint(s + 5, &v) < 0)
			error("buttonsctl: debug 0|1");
		debug = v != 0;
	}else if(strncmp(s, "debounce", 8) == 0){
		if(ctlint(s + 8, &v) < 0)
			error("buttonsctl: debounce <ms> (8..80)");
		if(v < SAMPLE_MS)
			v = SAMPLE_MS;
		if(v > 80)
			v = 80;
		debms = v;
	}else if(strncmp(s, "long", 4) == 0){
		if(ctlint(s + 4, &v) < 0)
			error("buttonsctl: long <ms> (200..5000)");
		if(v < 200)
			v = 200;
		if(v > 5000)
			v = 5000;
		longms = v;
	}else if(strncmp(s, "repeat", 6) == 0){
		if(ctlint(s + 6, &v) < 0)
			error("buttonsctl: repeat <ms> (100..5000)");
		if(v < 100)
			v = 100;
		if(v > 5000)
			v = 5000;
		rptms = v;
	}else if(strncmp(s, "reset", 5) == 0){
		lock(&evlk);
		nevents = 0;
		npresses = 0;
		unlock(&evlk);
	}else
		error("buttonsctl: use sound/tick/debug/debounce/long/repeat/reset");
	return n;
}

Dev buttonsdevtab = {
	'B',
	"buttons",

	devreset,
	devinit,
	devshutdown,
	buttonsattach,
	buttonswalk,
	buttonsstat,
	buttonsopen,
	devcreate,
	buttonsclose,
	buttonsread,
	devbread,
	buttonswrite,
	devbwrite,
	devremove,
	devwstat,
};

/*
 * Light sleep (sleep.c, through board.c): the press that woke the device
 * is not an event.  Called right at the wake, with interrupts still
 * masked, before the poll can see the press.  A button that woke it (in
 * pins) or is still down is taken as down with nothing pressed: its
 * down, long and up never reach the wm, even if it is let go before the
 * next sample.  The Power press must not toggle the keyboard.
 */
void
buttonswoke(ulong pins)
{
	int i, v;

	for(i = 0; i < Nbtn; i++){
		v = i2cpinread(btns[i].gpio);
		if(btns[i].gpio < 32 && (pins & (1UL<<btns[i].gpio)))
			v = 0;
		stable[i] = v;
		count[i] = 0;
		pressed[i] = 0;
		longdone[i] = 0;
	}
}

/* button events since boot: user input for the autosleep (sleep.c) */
ulong
buttonsinputs(void)
{
	return nevents;
}
