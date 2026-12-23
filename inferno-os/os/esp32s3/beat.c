/*
 * beat.c -- instrumentacao de "o kernel esta' vivo?" para o Sticky.
 *
 * O problema que isto investiga: o aparelho trava depois de algum tempo de
 * uso (o touch para de responder) e o boot e' sempre limpo.  A pergunta e'
 * se o kernel morreu (nada roda) ou se so' o caminho de entrada parou.
 *
 * Como este port NAO tem interrupcao de timer (clock.c vazio, nada de
 * tsleep), nao da' para criar um kproc que "acorda a cada 5 s": qualquer
 * kproc novo e' um laco de delay()+sched(), e mais um laco disputando a CPU
 * atrasaria o refresh do painel.  Entao a batida pega carona no kproc do
 * console (uartkproc, que ja' roda a cada ~2 ms) -- se ELE parar, o console
 * para junto, que e' justamente o sintoma visivel de kernel travado.
 *
 * Uma linha a cada 5 s no console:
 *
 *   beat: 12 ev=340 rd=338 poll=8123 ref=9 draw=2210 mem=6123KB/412 idle=2s
 *
 *   beat    numero de batidas (cada uma ~5 s)
 *   ev      eventos de touch injetados (mousetrack, devpointer.c)
 *   rd      leituras de /dev/pointer servidas ao wm (o wm consumiu o evento)
 *   poll    polls do GT911 que responderam (se para e ev nao sobe, o kproc
 *           do touch parou; se continua e ev nao sobe, o painel nao reporta)
 *   ref     refreshes do painel (epd.c)
 *   draw    escritas no /dev/draw (o wm/Tk desenhando)
 *   mem     memoria comprometida pelos pools do kernel / blocos vivos
 *   ram     SRAM interna do alocador, usado/total em KB (a parte fixa do
 *           kernel fica de fora; ver /dev/memstat e memstatstr em main.c)
 *   psram   PSRAM do alocador, usado/total em KB (sem o framebuffer)
 *   idle    segundos desde a ultima atividade (ev/rd/ref/draw)
 *
 * E, quando passa 10 s sem atividade NENHUMA:
 *
 *   beat: ALERTA sem atividade ha 12s (ev=.. rd=.. ref=.. draw=..)
 *
 * (uma vez ao cruzar o limiar, depois a cada 2 min, para nao inundar o
 * console; ao voltar a atividade sai `beat: atividade retomada ...`).
 *
 * Se o laco do console ficou parado por um tempo (kernel preso e depois
 * liberado), a batida seguinte denuncia o buraco:
 *
 *   beat: ALERTA o laco do console ficou 31s sem rodar (era 5s)
 *
 * O relogio e' o SYSTIMER (o mesmo do epd.c, ja' ligado no epdinit); sem
 * ele a batida cai num tempo aproximado contado em voltas do laco.
 *
 * BUILD: `make image BEAT=0` desliga (as funcoes continuam, sem imprimir).
 * Durante o fbdump (Ctrl-P) as linhas calam (`beatquiet`): um `beat:` no
 * meio do RLE quebra a contagem de pixels do despejo.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

#ifndef BEAT
#define	BEAT	1
#endif

enum {
	SYSTIMER	= 0x60023000,
	STCONF		= 0x00,
	STUNIT0_OP	= 0x04,
	STUNIT0_LO	= 0x44,
	STCLK_EN	= 1UL<<31,	/* SYSTIMER_CLK_EN */
	STUNIT0_EN	= 1UL<<30,	/* TIMER_UNIT0_WORK_EN */
	STUPDATE	= 1UL<<30,	/* comando: congela HI/LO */
	STVALID		= 1UL<<29,	/* pronto */
	STTICKUS	= 16,		/* UNIT0 = 16 MHz -> 1 us */

	Beatms		= 5000,		/* periodo da linha beat (default; beatset) */
	Idlems		= 10000,	/* limiar do ALERTA de inatividade */
	Alertms		= 300000,	/* repeticao do ALERTA enquanto parado */
	Stallms		= 15000,	/* buraco no laco do console que denuncia */
	Sample		= 32,		/* le' o relogio a cada N voltas do laco */
};

/*
 * Periodo da linha `beat: ...' (round 83).  Era a constante Beatms; o
 * perfil de energia passa a escolher (2 s no desempenho, 5 s no
 * equilibrado, 10 s no economico): a linha e' uma ida ao UART mais uma
 * varredura dos pools, e num aparelho a bateria isso conta.  O
 * `Stallms' (buraco no laco do console) NAO muda com o perfil.
 */
int	beatperiodms = Beatms;	/* also read by the Sticky's streams (devstreams.c) */

void
beatset(int ms)
{
	if(ms < 500)
		ms = 500;
	beatperiodms = ms;
}

/* Dis GC counters, for the idle-GC gate A/B (docs/baseline.md):
 * gcidle/gcidlepass live in os/port/dis.c (uvlong), the other two in gc.c */
extern uvlong	gcidle;
extern ulong	gcsweeps;
extern ulong	gcepochs;

/* contadores (incrementados nos caminhos quentes; ulong, sem lock) */
ulong	beatevents;		/* eventos de touch injetados */
ulong	beatreads;		/* leituras de /dev/pointer servidas */
ulong	beatpolls;		/* polls do GT911 que responderam (touch.c) */
ulong	beatrefs;		/* refreshes do painel */
ulong	beatdraws;		/* escritas no /dev/draw */

int	beatquiet;		/* 1 = sem linhas (o fbdump esta' despejando) */
static int	beatok;		/* 1 depois do beatstart() */
static int	beatseq;		/* numero de batidas */
static uvlong	beatlastus;	/* nowus() da ultima batida */
static uvlong	beatactivityus;	/* nowus() da ultima atividade */
static uvlong	beatalertus;	/* nowus() do ultimo ALERTA de inatividade */
static int	beatalerted;
static ulong	beatfakeus;	/* base de tempo sem SYSTIMER */
static int	beatsample;
static ulong	beatev0, beatrd0, beatref0, beatdraw0;	/* ultima amostra */
static ulong	beatrefline;	/* beatrefs na batida anterior (delta) */

/*
 * UNIT0 counts 16 MHz ticks in a 32-bit register, so the microsecond value
 * read here wraps every 2^28 us (~268 s).  The beat keeps the absolute
 * uptime by accumulating the full wraps: `vm' is a share of uptime, and a
 * run longer than 4.5 min would otherwise read the wrapped value as if the
 * clock had restarted.  The counter is only ever enabled (never reset) by
 * the epd driver, so a decrease means a real wrap.
 */
static ulong	beatuslast;	/* ultima leitura crua (us, 2^28) */
static uvlong	beatuswrap;	/* voltas completas do contador */

static uvlong
beatus(void)
{
	volatile ulong *op;
	ulong v, conf;
	uvlong us;
	int i, x;

	/*
	 * Not only the console kproc asks the time: the touch kproc does
	 * too (beatnowus).  One of them preempted between the latch and
	 * the wrap check below, the other one passes with a later value,
	 * and the first then sees its own as "the counter went back": a
	 * wrap that did not happen, 268 s added for good.  The soak test
	 * caught it as "the console loop did not run for 268s" about once
	 * an hour.  The latch (STUPDATE) is one register for both as well.
	 */
	x = splhi();
	conf = *(volatile ulong*)(SYSTIMER+STCONF);
	if((conf & (STCLK_EN|STUNIT0_EN)) != (STCLK_EN|STUNIT0_EN)){
		/* outro driver (epd) liga; aqui so' evitamos ler um contador
		 * morto.  Nao mexemos no CONF: o epd imprime a transicao. */
		if((conf & STCLK_EN) == 0){
			splx(x);
			return 0;
		}
	}
	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			break;
	if(i == 200){
		splx(x);
		return 0;
	}
	v = *(volatile ulong*)(SYSTIMER+STUNIT0_LO) / STTICKUS;
	if(v < beatuslast)
		beatuswrap += 1UL << 28;
	beatuslast = v;
	us = beatuswrap + v;
	splx(x);
	return us;
}

/*
 * Os contadores sao incrementados nos caminhos quentes (um evento de
 * touch, uma leitura do wm, um refresh, cada escrita no /dev/draw), entao
 * aqui NAO se le relogio: quem carimba a atividade e' o beatcheck(), que
 * compara os contadores com os da volta anterior (~64 ms de resolucao).
 *
 * O wm consome os eventos: cada leitura de /dev/pointer que devolve um
 * evento anda `beatreads'.  Se ev cresce e rd nao, o wm parou de ler; se
 * os dois crescem e ref nao, o problema esta' depois do wm.
 */
void
beattouch(int kind)
{
	switch(kind){
	case 0:
		beatevents++;
		break;
	case 1:
		beatreads++;
		break;
	case 2:
		/* poll do GT911: NAO e' atividade (acontece 50x/s mesmo sem
		 * dedo); serve para separar "kproc do touch vivo" de "painel
		 * sem evento" quando o touch para de responder */
		beatpolls++;
		break;
	}
}

/*
 * Relogio do beat (us) para quem precisa esperar tempo de verdade: sem
 * interrupcao de timer, o unico relogio e' o SYSTIMER.  Devolve 0 se ele
 * nao estiver contando.
 */
ulong
beatnowus(void)
{
	/* the callers (touch.c) only take differences shorter than the
	 * 2^28 us wrap, and unsigned subtraction stays correct modulo 2^32 */
	return (ulong)beatus();
}

void
beatrefresh(void)
{
	beatrefs++;
}

void
beatdraw(void)
{
	beatdraws++;
}

/* ms desde a ultima atividade (beatus() e' em us) */
static int
beatidlems(uvlong now)
{
	if(now == 0 || beatactivityus == 0 || now < beatactivityus)
		return 0;
	return (int)((now - beatactivityus) / 1000);
}

/*
 * Memoria dos pools do kernel (main/heap/image) sem tocar na struct Pool
 * (ela e' opaca fora do alloc.c): o poolread() formata uma linha por pool
 *
 *   cursize  maxsize  hw  nalloc  nfree  nbrk  poolmax  nome
 *
 * e daqui saem os KB comprometidos (cursize) e os blocos vivos
 * (nalloc-nfree) -- um vazamento aparece como esses numeros crescendo
 * entre batidas.
 */
static void
beatpools(ulong *kb, ulong *live)
{
	char buf[480];
	char *p, *e;
	ulong cur, nalloc, nfree;
	int i, n;

	n = poolread(buf, (int)sizeof buf - 1, 0);
	if(n <= 0)
		return;
	buf[n] = 0;
	p = buf;
	for(i = 0; i < 3; i++){
		cur = strtoul(p, &e, 10);
		if(e == p)
			break;
		p = e;
		strtoul(p, &e, 10);	/* maxsize */
		p = e;
		strtoul(p, &e, 10);	/* hw */
		p = e;
		nalloc = strtoul(p, &e, 10);
		p = e;
		nfree = strtoul(p, &e, 10);
		p = e;
		*kb += cur / 1024;
		*live += nalloc - nfree;
		while(*p != 0 && *p != '\n')
			p++;
		if(*p != 0)
			p++;
	}
}

/*
 * Board work that rides on the beat (no kproc of its own, so no extra
 * kernel stack in DRAM): the Sticky's battery log (bq27220.c).  Called
 * from the console kproc right after each `beat:' line.
 */
void	(*beathook)(void);

int	beatcpu = -1;	/* CPU busy % over the last beat (clock.c cpubusy) */

static void
beatprint(uvlong now, int stallms)
{
	static uvlong cpulast, cpuidle;
	ulong mem, live, sused, stotal, pused, ptotal;
	int vmidle;

	mem = 0;
	live = 0;
	beatpools(&mem, &live);
	/* used/total per memory, the same numbers as /dev/memstat */
	memstat(&sused, &stotal, &pused, &ptotal);
	vmidle = now ? (int)(disidleus*100/now) : 0;
	beatcpu = cpubusy(&cpulast, &cpuidle);
	if(stallms > 0)
		print("beat: ALERT the console loop did not run for %ds (period %ds) "
			"ev=%lud rd=%lud poll=%lud ref=%lud draw=%lud\n",
			stallms/1000, beatperiodms/1000,
			beatevents, beatreads, beatpolls, beatrefs, beatdraws);
	print("beat: %d ev=%lud rd=%lud poll=%lud ref=%lud(+%lud) draw=%lud "
		"flush=%lud skip=%lud/%lud/%lud mem=%ludKB/%lud ram=%lud/%ludK psram=%lud/%ludK "
		"procs=%d/%d cpu=%d%% vm=%d%% gc=%lud/%lud/%lud idle=%ds\n",
		beatseq, beatevents, beatreads, beatpolls, beatrefs,
		beatrefs - beatrefline, beatdraws,
		epdflushcalls, epdskiphash, epdskipaa, epdskipnofb,
		mem, live, (sused+1023)/1024, stotal/1024,
		(pused+1023)/1024, ptotal/1024,
		nprocs(), conf.nproc, beatcpu, vmidle,
		(ulong)gcidle, gcsweeps, gcepochs, beatidlems(now)/1000);
	beatrefline = beatrefs;
	if(beathook != nil)
		beathook();
}

/*
 * Chamado pelo kproc do console (uartkproc) a cada volta (~2 ms).  A
 * leitura do relogio e' escalonada (1 a cada Sample voltas); a linha sai
 * a cada Beatms.
 */
void
beatcheck(void)
{
	uvlong now, dt;
	int idle, stall;

	if(!beatok || beatquiet)
		return;
	if(++beatsample < Sample)
		return;
	beatsample = 0;
	now = beatus();
	if(now == 0){
		/* sem SYSTIMER: tempo aproximado (Sample voltas ~ 2 ms) */
		beatfakeus += (ulong)Sample * 2000;
		now = beatfakeus;
	}
	if(beatlastus == 0){
		beatlastus = now;
		beatactivityus = now;
		return;
	}
	/* qualquer contador que andou = atividade (touch, wm lendo, refresh,
	 * desenho) */
	if(beatevents != beatev0 || beatreads != beatrd0 ||
	   beatrefs != beatref0 || beatdraws != beatdraw0){
		beatev0 = beatevents;
		beatrd0 = beatreads;
		beatref0 = beatrefs;
		beatdraw0 = beatdraws;
		beatactivityus = now;
	}
	dt = now - beatlastus;
	idle = beatidlems(now);

	stall = 0;
	if(dt > (ulong)Stallms*1000)
		stall = (int)(dt/1000);
	if(dt >= (ulong)beatperiodms*1000 || stall){
		beatseq++;
		beatprint(now, stall);
		beatlastus = now;
		/* rede de seguranca do perfil: sem painel (ou sem refresh) as
		 * marcas do boot sairiam nunca (perf.c; idempotente) */
		if(beatseq == 5)
			perfdump();
		if(beatseq == 2)
			klogconsole(1);	/* rede de seguranca: sem refresh, solta o log */
	}

	/* ALERTA de inatividade: uma vez ao cruzar o limiar, depois a
	 * cada Alertms, e um aviso quando voltar */
	if(idle >= Idlems){
		if(!beatalerted || now - beatalertus >= (ulong)Alertms*1000){
			print("beat: ALERT no activity for %ds (ev=%lud rd=%lud poll=%lud ref=%lud draw=%lud)\n",
				idle/1000, beatevents, beatreads, beatpolls, beatrefs, beatdraws);
			beatalertus = now;
			beatalerted = 1;
		}
	}else if(beatalerted){
		print("beat: activity resumed (idle=%ds ev=%lud rd=%lud poll=%lud ref=%lud draw=%lud)\n",
			idle/1000, beatevents, beatreads, beatpolls, beatrefs, beatdraws);
		beatalerted = 0;
	}
}

/*
 * Chamado uma vez no kdemoproc, depois de epd/touch/sensores: daqui em
 * diante o kproc do console imprime a batida.  O SYSTIMER ja' esta' ligado
 * pelo epdinit (epd: clock ok), entao a base de tempo e' a real.
 */
void
beatstart(void)
{
	uvlong now;

	/* the portable devices call these through optional hooks */
	pointerhook = beattouch;
	drawwritehook = beatdraw;
	if(!BEAT)
		return;
	now = beatus();
	if(now == 0)
		print("beat: no SYSTIMER; time estimated from loop turns\n");
	beatlastus = now;
	beatactivityus = now;
	beatalertus = now;
	beatrefline = beatrefs;
	beatseq = 0;
	beatev0 = beatevents;
	beatrd0 = beatreads;
	beatref0 = beatrefs;
	beatdraw0 = beatdraws;
	beatok = 1;
	print("beat: start (period %ds, idle alert %ds, pool memory)\n",
		beatperiodms/1000, Idlems/1000);
}
