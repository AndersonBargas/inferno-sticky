/*
 * wifi/osi_block.c -- o bloqueio de verdade da Fase C.
 *
 * O problema (docs/port-plan.md §86.9): o blob chama as funcoes da vtable
 * de dentro de uma janela de registrador rotacionada (ABI windowed), e o
 * `setlabel/gotolabel` do Inferno so' conhece sp/pc/a12..a15 -- trocar de
 * processo ali perderia TODAS as janelas vivas.  Ate' a Fase B o shim
 * devolvia "falhou" na hora (`_semphr_take`/`_queue_recv` com espera) e a
 * ppTask nunca rodava.
 *
 * Aqui o bloqueio e' de verdade:
 *
 *   1. `wifi_block()` salva as janelas 0..WINDOWBASE (as vivas) numa area
 *      por processo (Wsave), troca para uma pilha privada em
 *      WINDOWBASE=0 e chama o `sleep()`/`tsleep()` normal do kernel --
 *      que e' call0 e ja' e' o caminho validado no silencio (§69.3);
 *   2. ao acordar, `wifi_win_block` (wblock.S) restaura as janelas, o
 *      WINDOWSTART e o PS e devolve o controle para a implementacao
 *      call0, que retorna ao blob pelo retw do trampolim.
 *
 * Quem pode bloquear: qualquer processo de kernel do nosso lado (a ppTask
 * do blob, o kproc do timer, o kproc do teste de scan).  Contexto de boot
 * (`up == nil`) e ISR (`INTLEVEL != 0`) nao bloqueiam: devolvem falha como
 * antes, e o chamador segue o caminho antigo.
 *
 * O autoteste (`wifi_blocktest`) exercita o caminho completo no QEMU:
 * uma funcao WINDOWED chama um trampolim, que chama um callback call0 que
 * bloqueia; outro kproc acorda; o callback confere WINDOWBASE e os
 * registradores callee-saved na volta.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

/* O layout tem que casar com wifi/wblock.S (offsets literais). */
typedef struct Wsave Wsave;
struct Wsave {
	ulong	*wptr[16];		/*   0 */
	ulong	wb;			/*  64 */
	ulong	mask;			/*  68 */
	ulong	ps;			/*  72 */
	ulong	result;			/*  76 */
	ulong	ssp;			/*  80 */
	void	(*fn)(Wsave*);		/*  84 */
	ulong	wsorig;			/*  88: WINDOWSTART de origem */
	ulong	pad[9];			/*  92..127 (o .S usa offset fixo) */
	ulong	regs[16][16];		/* 128 */
	Rendez	*r;			/* 1152 */
	int	(*pred)(void*);		/* 1156 */
	void	*arg;			/* 1160 */
	int	ms;			/* 1164 */
	ulong	magic;			/* 1168 */
	Rendez	dr;			/* 1172: espera de task_delay */
	int	busy;			/* hook do sched em andamento */
};

typedef char wsave_check_wb[offsetof(Wsave, wb) == 64 ? 1 : -1];
typedef char wsave_check_mask[offsetof(Wsave, mask) == 68 ? 1 : -1];
typedef char wsave_check_ps[offsetof(Wsave, ps) == 72 ? 1 : -1];
typedef char wsave_check_result[offsetof(Wsave, result) == 76 ? 1 : -1];
typedef char wsave_check_ssp[offsetof(Wsave, ssp) == 80 ? 1 : -1];
typedef char wsave_check_fn[offsetof(Wsave, fn) == 84 ? 1 : -1];
typedef char wsave_check_wsorig[offsetof(Wsave, wsorig) == 88 ? 1 : -1];
typedef char wsave_check_regs[offsetof(Wsave, regs) == 128 ? 1 : -1];

enum {
	NWSAVE		= 16,
	WSSTACK		= 2048,
	WSMAGIC		= 0x57424c4b,	/* 'WBLK' */
};

extern void	wifi_win_block(Wsave*);

static Wsave	*wsaves[NWSAVE];
static Proc	*wsprocs[NWSAVE];
static int	nwsave;

int		wifi_block_logged;
/*
 * Durante o bring-up (init+start num kproc PriLock) NINGUEM bloqueia:
 * o bloqueio chamaria sched() no meio da cadeia windowed do init (WB=6,
 * ate' 14) e o chaveamento de janelas ali e' o proximo item a fechar
 * (docs/port-plan.md §89).  O blob ignora o retorno do _semphr_take do
 * pp_create_task (como no boot), entao devolver 0 mantem o init andando.
 */
int		wifi_noblock;
int		wifi_block_count;
int		wifi_block_wakes;

int
wifi_getwb(void)
{
	ulong wb;

	asm volatile("rsr %0, windowbase" : "=r"(wb));
	return (int)wb;
}

int
wifi_getws(void)
{
	ulong ws;

	asm volatile("rsr %0, windowstart" : "=r"(ws));
	return (int)ws;
}

/* WIFITRACE: buffer dos argumentos (o tracer asm salva/restaura) e o
 * emissor.  So' imprime no contexto de boot (`up == nil`). */
ulong		wifi_trace_save[6];
static int	wifi_trace_n;

void
wifi_trace_print(int slot, ulong ra, int out)
{
	char b[80];

	if(wifi_trace_n >= 800)
		return;
	wifi_trace_n++;
	/* intrputs: sem locks e sem waserror (o print normal pode chamar
	 * sched no unlock e aqui estamos no meio de uma cadeia windowed) */
	snprint(b, sizeof b, "wifi: [t] %c %d ra=%p us=%lud\n",
		out ? '<' : '>', slot, (void*)ra, (ulong)clockus());
	intrputs(b);
}

static ulong
getws(void)
{
	ulong ws;

	asm volatile("rsr %0, windowstart" : "=r"(ws));
	return ws;
}

static ulong
getwb(void)
{
	ulong wb;

	asm volatile("rsr %0, windowbase" : "=r"(wb));
	return wb;
}

void
wifi_block_helper(Wsave *s)
{
	int r;

	if(s->ms == -3){	/* modo sched(): o kernel chamou sched() com
				 * a janela rotacionada (lock/print/unlock).
				 * Aqui ja' estamos em WB=0 na pilha privada. */
		sched();
		s->result = 1;
		return;
	}
	if(s->ms == -2){	/* tortura: salva/restaura sem dormir */
		s->result = 1;
		return;
	}
	r = s->pred != nil ? s->pred(s->arg) : 0;
	if(!r){
		if(s->ms < 0)
			sleep(s->r, s->pred, s->arg);
		else
			tsleep(s->r, s->pred, s->arg, s->ms);
		r = s->pred != nil ? s->pred(s->arg) : 1;
	}
	s->result = r ? 1 : 0;
}

/*
 * Per-process window spill tables (trap.S).  A table is a 64-byte header
 * (count in word 0) and 128 entries of 64 bytes.  `_winspillp` points at
 * the running process's table; sched() calls winspill_switch() before
 * resuming a process.  Processes with no Wsave use the default table.
 */
enum {
	SPILLN		= 128,
	SPILLSZ		= 64 + SPILLN*64,
};
extern ulong	*_winspillp;
extern ulong	_winspilldef[];
static ulong	*wsspill[NWSAVE];

void
winspill_switch(Proc *p)
{
	int i;

	/* the scheduler runs at WINDOWBASE=0; a process resumed here is
	 * either plain call0 (only window 0 live) or resumes inside
	 * wifi_win_block, which writes its own WINDOWSTART back */
	asm volatile("movi a8, 1; wsr a8, windowstart; rsync" ::: "a8");

	for(i = 0; i < nwsave; i++)
		if(wsprocs[i] == p){
			_winspillp = wsspill[i];
			return;
		}
	_winspillp = _winspilldef;
}

/*
 * A slot for `up'.  `lazy' is the sched() hook asking from the middle of
 * a chain; otherwise the process is at rest in call0 and what the default
 * table holds is not its own.  Slots given back by wifi_wsave_leave are
 * used again before new ones are made.
 */
static Wsave*
wsave_new(int lazy)
{
	Wsave *s;
	uchar *stk;
	ulong *sp, n;
	int i, x;

	x = splhi();
	for(i = 0; i < nwsave; i++)
		if(wsprocs[i] == nil)
			break;
	if(i < nwsave){
		s = wsaves[i];
		sp = wsspill[i];
		s->busy = 0;
		sp[0] = 0;
		goto take;
	}
	splx(x);

	if(nwsave >= NWSAVE)
		return nil;
	s = mallocz(sizeof *s, 1);
	if(s == nil)
		return nil;
	stk = malloc(WSSTACK);
	if(stk == nil){
		free(s);
		return nil;
	}
	sp = mallocz(SPILLSZ, 1);
	if(sp == nil){
		free(stk);
		free(s);
		return nil;
	}
	for(i = 0; i < 16; i++)
		s->wptr[i] = &s->regs[i][0];
	s->ssp = ((ulong)(stk + WSSTACK) & ~15UL) - 32;
	s->fn = wifi_block_helper;
	s->magic = WSMAGIC;
	x = splhi();
	if(nwsave >= NWSAVE){		/* the mallocs may have slept */
		splx(x);
		free(sp);
		free(stk);
		free(s);
		return nil;
	}
	i = nwsave;
	wsspill[i] = sp;
	wsaves[i] = s;
	nwsave++;
take:
	/* a process already in a chain may have windows spilled in the
	 * default table (spilled before its first block): they are its own,
	 * since any other process leaves the default table balanced when it
	 * is switched out.  Move them to the new table and switch to it. */
	if(_winspillp == _winspilldef){
		if(lazy){
			n = _winspilldef[0];
			if(n > SPILLN)
				n = SPILLN;
			memmove(sp, _winspilldef, 64 + n*64);
			_winspilldef[0] = 0;
		}
		_winspillp = sp;
	}
	wsprocs[i] = up;
	splx(x);
	return s;
}

static Wsave*
wsave_find(void)
{
	int i;

	for(i = 0; i < nwsave; i++)
		if(wsprocs[i] == up)
			return wsaves[i];
	return nil;
}

static Wsave*
wsave_of(void)
{
	Wsave *s;

	s = wsave_find();
	if(s == nil)
		s = wsave_new(1);
	return s;
}

/*
 * wifi_callw (osi.c) brackets every call into the blob with these.  Any
 * process can make one: a write to /net/ether0/clone or a read of ifstats
 * runs in the process of the program that did it.  Without a slot its
 * windows spill to the shared default table, and wifi_win_active() cannot
 * tell a chain that wrapped to WINDOWBASE 0 from a process at rest: a
 * switch there mixed two processes' windows (a code-64 fault under
 * esp_wifi_connect_internal, whose chain is deep enough to wrap).
 *
 * enter returns 1 if it took a slot, which leave then gives back; a
 * process that already has one (the radio's kprocs, or a call nested in
 * another) keeps it.  At interrupt level nothing switches, and nothing
 * can be allocated.
 */
int
wifi_wsave_enter(void)
{
	static int warned;

	if(up == nil || !islo() || (getwb() & 15) != 0)
		return 0;
	if(wsave_find() != nil)
		return 0;
	if(wsave_new(0) == nil){
		if(!warned++)
			print("wifi: no window slot for %s (%d in use)\n", up->text, nwsave);
		return 0;
	}
	return 1;
}

void
wifi_wsave_leave(void)
{
	int i, x;

	x = splhi();
	for(i = 0; i < nwsave; i++)
		if(wsprocs[i] == up){
			/* back at rest in call0: only window 0 is live */
			asm volatile("movi a8, 1; wsr a8, windowstart; rsync" ::: "a8");
			wsspill[i][0] = 0;
			_winspillp = _winspilldef;
			wsprocs[i] = nil;
			break;
		}
	splx(x);
}

static int
wifi_never(void *a)
{
	USED(a);
	return 0;
}

static Rendez	wdelay_r;		/* so' para contexto WB=0 */

/*
 * int wifi_block(Rendez *r, int (*pred)(void*), void *arg, uint ticks)
 *
 * Bloqueia ate' `pred(arg)` (devolve 1) ou o timeout (devolve 0);
 * `ticks == ~0` = sem timeout (portMAX_DELAY do IDF, 1 tick = 10 ms).
 */
int
wifi_block(Rendez *r, int (*pred)(void*), void *arg, uint ticks)
{
	int ms;

	if(up == nil || r == nil || pred == nil || ticks == 0)
		return 0;
	if((intrgetps() & 0xf) != 0)	/* ISR ou secao critica: nao dorme */
		return 0;
	if(wifi_noblock)
		return 0;
	if(pred(arg))
		return 1;
	if(ticks == ~0UL)
		ms = -1;
	else if(ticks > 0x7fffffff/10)
		ms = 0x7fffffff;
	else
		ms = (int)ticks * 10;	/* HZ=100: 1 tick = 10 ms */
	if(!wifi_block_logged){
		wifi_block_logged = 1;
		wifi_osi_log("block: first real block (up %p, wb=%d, %s)",
			up, getwb(), ms < 0 ? "no timeout" : "with timeout");
	}
	wifi_block_count++;
	if(ms < 0)
		sleep(r, pred, arg);
	else
		tsleep(r, pred, arg, ms);
	if(pred(arg)){
		wifi_block_wakes++;
		return 1;
	}
	return 0;
}

/*
 * void wifi_delay(uint ticks) -- o vTaskDelay do blob.  `sleep`/`tsleep`
 * em qualquer WINDOWBASE (o hook do sched() salva/restaura as janelas).
 */
void
wifi_delay(uint ticks)
{
	int ms;

	if(up == nil || ticks == 0 || (intrgetps() & 0xf) != 0)
		return;
	ms = (int)ticks * 10;
	tsleep(&wdelay_r, wifi_never, nil, ms);
}

/*
 * int wifi_win_sched(void) -- chamado pelo sched() do kernel quando
 * WINDOWBASE != 0 (ver os/port/proc.c e docs/port-plan.md §87.2).
 *
 * O kernel e' call0, mas o blob roda windowed: um `sched()` disparado de
 * dentro da cadeia do blob (um lock do print, um unlock com processo de
 * prioridade maior, o sleep da ppTask) trocaria de processo com as
 * janelas 0..W vivas -- e o setlabel/gotolabel do Inferno nao conhece
 * WINDOWBASE.
 *
 * Aqui salvamos as janelas 0..W, trocamos para a pilha privada em
 * WINDOWBASE=0 e chamamos o sched() de verdade (que agora ve' WB=0); na
 * volta restauramos as janelas e o PS e devolvemos o controle para o
 * chamador C, que continua em WB=W.
 */
/*
 * Pre-cria a Wsave do processo atual.  Tem que ser chamada em WINDOWBASE=0
 * (inicio do kproc), ANTES de qualquer chamada ao blob: o hook do sched()
 * nao pode alocar memoria no meio de uma cadeia windowed (o malloc pega
 * locks e o unlock pode chamar sched() -> recursao no hook).
 */
int
wifi_wsave_prepare(void)
{
	if(up == nil)
		return -1;
	if(wsave_find() == nil && wsave_new(0) == nil)
		return -1;
	return 0;
}

static int	wifi_hook_n;
static void
wifi_hook_trace(char tag, ulong wb, ulong ws)
{
	char b[80];

	if(wifi_hook_n >= 60)
		return;
	wifi_hook_n++;
	snprint(b, sizeof b, "[wifi] hook%c wb=%lud ws=0x%lux up=%p\n",
		tag, wb, ws, up);
	intrputs(b);
}

/* a sched() inside a windowed chain that the hook cannot take: the
 * process will come back at the wrong WINDOWBASE.  Say so, once each. */
ulong	wifi_sched_caller;

static void
wifi_win_fallback(char *why, ulong wb)
{
	static int n;
	char b[96];
	ulong ps;

	if(n >= 10)
		return;
	n++;
	asm volatile("rsr %0, ps" : "=r"(ps));
	snprint(b, sizeof b, "[wifi] sched hook fallback (%s) wb=%lud ps=%#lux up=%p from %#lux\n",
		why, wb, ps, up, wifi_sched_caller);
	intrputs(b);
}

int
wifi_win_sched(void)
{
	Wsave *s;
	ulong wb;

	if(up == nil)
		return -1;
	wb = getwb();		/* any WINDOWBASE: wifi_win_block saves the
				 * whole register file */
	s = wsave_of();
	if(s == nil){
		wifi_win_fallback("nowsave", wb);
		return -1;
	}
	if(s->busy){		/* ja' estamos dentro do hook (recursao) */
		wifi_win_fallback("busy", wb);
		return -1;
	}
	s->busy = 1;
	s->result = 0;
	s->wb = wb;
	s->wsorig = getws();
	s->mask = 0x5555UL & ((1UL << (wb + 1)) - 1);
	s->r = nil;
	s->pred = nil;
	s->arg = nil;
	s->ms = -3;
	wifi_win_block(s);
	s->busy = 0;
	return 0;
}

/*
 * Is the running process inside a windowed chain?  WINDOWBASE != 0 is
 * not enough: a chain deeper than the 16 register units wraps, and can
 * sit at WINDOWBASE 0 with its older windows live (WINDOWSTART) or
 * spilled (the process's spill table).  A process at rest in call0 has
 * WINDOWBASE 0 and nothing spilled.
 */
int
wifi_win_active(void)
{
	if(up == nil)
		return 0;
	/* a chain that wrapped to 0 has spilled at least window 0.  Only
	 * a process's own table counts: the default table is shared (boot
	 * context, ISRs, plain call0 processes), and round 11 found boot
	 * leftovers there that made every process look windowed. */
	return (getwb() & 15) != 0
		|| (_winspillp != _winspilldef && _winspillp[0] != 0);
}

/* ------------------------------------------------------------------ */
/* Autoteste do chaveamento em janela (roda no QEMU e no silicio)      */

extern void	*wifi_lastq;
extern Rendez	*wifi_lastrendez;

extern int	wbt_run(void *fn, void *arg);	/* wifi/blocktest.c (windowed) */
extern int	wbt_tramp(void *fn, void *arg);	/* wifi/wblock.S (windowed) */

static Rendez	wbtr;			/* o callback dorme aqui */
static Rendez	wbtdone;		/* o driver espera o fim */
static Rendez	wbtw;			/* o waker dorme aqui */
static int	wbt_go;
static int	wbt_ready;
static int	wbt_done;
static int	wbt_result;
static int	wbt_fail;
static int	wbt_wbpre;
static int	wbt_wbpost;

static int
wbt_pred(void *a)
{
	USED(a);
	return wbt_go != 0;
}

static int
wbt_never(void *a)
{
	USED(a);
	return 0;
}

static int
wbt_isdone(void *a)
{
	USED(a);
	return wbt_done != 0;
}

static int
wbt_isready(void *a)
{
	USED(a);
	return wbt_ready != 0;
}

static int
wbt_cb(void *arg)
{
	ulong wb0, wb1, v;

	v = (ulong)arg;
	/* O relogio interrompe a cadeia windowed: o RFE tem que devolver o
	 * WINDOWBASE certo (se nao, TODO o resto quebra no silicio, onde o
	 * MAC/BB tambem interrompe).  50 ms = ~5 ticks. */
	wbt_wbpre = getwb();
	delay(50);
	wbt_wbpost = getwb();
	if(wbt_wbpre != 4 || wbt_wbpost != 4)
		wbt_fail = 1;
	{
		Wsave *t;
		ulong wb_a, wb_b;

		t = wsave_of();
		wb_a = getwb();
		if(t != nil){
			t->wb = wb_a;
			t->wsorig = getws();
			t->mask = 0x5555UL & ((1UL << (wb_a + 1)) - 1);
			t->r = &t->dr;
			t->pred = wifi_never;
			t->arg = nil;
			t->ms = -2;
			t->result = 0;
			wifi_win_block(t);
		}
		wb_b = getwb();
		if(wb_a != 4 || wb_b != 4 || t == nil || t->result != 1)
			wbt_fail = 1;
	}
	wb0 = getwb();
	wbt_ready = 1;
	if(wbt_fail){
		wbt_result = -7;
		return -7;
	}
	if(wb0 != 4){
		wbt_result = -1;
		return -1;
	}
	if(wifi_block(&wbtr, wbt_pred, nil, ~0UL) != 1){
		wbt_result = -2;
		return -2;
	}
	wb1 = getwb();
	if(wb1 != 4){
		wbt_result = -3;
		return -3;
	}
	if(v != 0x1234abcdUL){
		wbt_result = -4;
		return -4;
	}
	wbt_result = 0x5a;
	return 0x5a;
}

static void
wbtproc(void *arg)
{
	ulong a[6];
	int r;

	USED(arg);
	wifi_wsave_prepare();
	memset(a, 0, sizeof a);
	/* wbt_run(fn = wbt_cb, arg = 0x1234abcd): a funcao windowed
	 * (janela 2) chama o wbt_tramp (janela 4), que chama o wbt_cb
	 * call0 -- a mesma profundidade da ppTask no _queue_recv. */
	a[0] = (ulong)wbt_cb;
	a[1] = 0x1234abcdUL;
	r = (int)wifi_callw((void*)wbt_run, a);
	if(wbt_result == 0x5a && r != 0x5b)
		wbt_result = -5;	/* volta pelo retw com lixo */
	wbt_done = 1;
	wakeup(&wbtdone);
}

static void
wbtwake(void *arg)
{
	USED(arg);
	/* espera o callback chegar no ponto de bloqueio */
	while(!wbt_ready)
		tsleep(&wbtw, wbt_never, nil, 10);
	tsleep(&wbtw, wbt_never, nil, 100);
	wbt_go = 1;
	wakeup(&wbtr);
	/* mais 100 ms e o teste fecha (se o chaveamento falhou, nao trava o
	 * boot: o driver tem timeout) */
	tsleep(&wbtw, wbt_never, nil, 200);
	if(!wbt_done){
		wbt_result = -9;
		wbt_done = 1;
		wakeup(&wbtdone);
	}
}

#ifdef FAULTTEST
/*
 * Processes that never asked for a slot, each blocked at the bottom of a
 * chain that wrapped, all at once; and more of them, one after another,
 * than there are slots.
 */
extern int	wbt_deep(int, void*, void*);	/* wifi/blocktest.c (windowed) */
enum { Ndeep = 3, Ndeeprun = 24 };
static int	wbd_bad, wbd_done;

static int
wbd_cb(void *arg)
{
	Rendez r;

	memset(&r, 0, sizeof r);
	tsleep(&r, wifi_never, nil, 10 + ((int)arg & 3)*10);
	return (int)arg;
}

static void
wbdproc(void *a)
{
	ulong v[6];
	int i, n, k, r;

	k = (int)a;
	for(i = 0; i < 10; i++){
		n = 6 + i%9;		/* 6 first: no earlier switch gave a slot */
		memset(v, 0, sizeof v);
		v[0] = n;
		v[1] = (ulong)wbd_cb;
		v[2] = k*1000 + i;
		r = (int)wifi_callw((void*)wbt_deep, v);
		if(r != k*1000 + i + n*(n+1)/2 || getwb() != 0)
			wbd_bad++;
	}
	wbd_done++;
}

static void
wifi_deeptest(void)
{
	int i, k, base;
	Rendez r;

	memset(&r, 0, sizeof r);
	base = nwsave;
	for(i = 0; i < Ndeeprun; i += Ndeep){
		wbd_done = 0;
		for(k = 0; k < Ndeep; k++)
			kproc("wbdeep", wbdproc, (void*)(i + k), 0);
		for(k = 0; k < 300 && wbd_done < Ndeep; k++)
			tsleep(&r, wifi_never, nil, 10);
		if(wbd_done < Ndeep)
			wbd_bad += 1000;
	}
	print("wifi: deeptest %s (%d procs, %d bad, slots %d -> %d)\n",
		wbd_bad == 0 && nwsave <= base + Ndeep ? "ok" : "FAILED",
		Ndeeprun, wbd_bad, base, nwsave);
}
#endif

void
wifi_blocktest(void)
{
	int i;

	wbt_go = 0;
	wbt_fail = 0;
	wbt_ready = 0;
	wbt_done = 0;
	wbt_result = -8;
	kproc("wbt", wbtproc, nil, 0);
	kproc("wbtwake", wbtwake, nil, 0);
	for(i = 0; i < 1000 && !wbt_done; i++)
		tsleep(&wbtdone, wbt_isdone, nil, 10);
	print("wifi: blocktest %s (wb 0->8->4, with tick: %d->%d, r=0x%x)\n",
		wbt_result == 0x5a ? "ok" : "FAILED",
		wbt_wbpre, wbt_wbpost, wbt_result);
#ifdef FAULTTEST
	{
		extern void wifi_timertest(void);	/* osi.c */

		wifi_timertest();
	}
	wifi_deeptest();
#endif
}

/*
 * Acorda a ppTask sem mensagem: ela volta do sleep, ve' a fila vazia e
 * dorme de novo.  Valida o caminho de wake (wakeup -> ready -> sched ->
 * restauracao das janelas) no QEMU, onde nao ha' radio.
 */
void
wifi_test_wake(void)
{
	if(wifi_lastrendez == nil)
		return;
	wakeup(wifi_lastrendez);
}

/* ------------------------------------------------------------------ */
/* kprocs do WiFi                                                      */

static Rendez	wtimer_r;
static int	wifi_timer_stop;
int		wifi_timer_ticks;

/*
 * O papel da "esp_timer task" do IDF: dispara os ets_timer do blob.  Roda
 * como kproc proprio (nao no laco do teste) e dorme em tsleep -- assim o
 * scan avanca de canal sozinho e o shell nao perde a CPU.
 */
extern void	wifi_phy_track(void);

void
wifi_timer_kproc(void *arg)
{
	int pri;
	static int warned;

	USED(arg);
	wifi_wsave_prepare();
	pri = up->pri;
	for(;;){
		if(wifi_timer_stop)
			break;
		wifi_timer_poll();
		wifi_phy_track();	/* osi.c: IDF's 1 s PLL tracking */
		wifi_timer_ticks++;
		/*
		 * Round 22: this loop held the CPU for good.  It came back from
		 * the blob's callbacks at PriLock (0), the top priority: a
		 * lock released out of order leaves the priority of the last
		 * lock() behind (taslock.c), so every other process starved.
		 * No lock is held here, so put the base priority back.
		 */
		if(up->pri != pri){
			if(!warned++)
				print("wifi: timer kproc came back at pri %d, reset to %d\n", up->pri, pri);
			up->pri = pri;
		}
		/* at least one tick: tsleep(2 ms) is 0 ticks at HZ 100 and
		 * returned at once (tfn: ticks >= twhen), a busy loop */
		tsleep(&wtimer_r, wifi_never, nil, MS2HZ);
	}
	for(;;)
		sleep(&wtimer_r, wifi_never, nil);
}

void
wifi_timer_start(void)
{
	wifi_timer_stop = 0;
	kproc("wifi.timer", wifi_timer_kproc, nil, 0);
}

/* boot is over: windowed chains of the boot context (up == nil) all
 * returned, so whatever is left in the default spill table is a leak.
 * Report and drop it. */
void
wifi_spill_bootcheck(void)
{
	ulong n;
	int x;

	x = splhi();
	n = _winspilldef[0];
	_winspilldef[0] = 0;
	splx(x);
	print("wifi: default spill table after boot: %lud entries%s\n", n,
		n ? " (dropped: leaked by the boot bring-up)" : "");
}

/* ISR-safe: every process that ever blocked inside the blob, its state,
 * where it sleeps and its spill table (called from the WIFIPROF dump) */
void
wifi_wsave_dump_isr(void)
{
	int i;
	char b[160];
	Proc *p;
	Wsave *w;

	for(i = 0; i < nwsave; i++){
		p = wsprocs[i];
		w = wsaves[i];
		snprint(b, sizeof b, "[wifi] prof: wsave %d proc %p %s state %d pc %#lux r %p | s.r %p s.ms %d busy %d wb %lud | spill %lud\n",
			i, p, p != nil ? p->text : "?", p != nil ? p->state : -1,
			p != nil ? p->pc : 0, p != nil ? p->r : nil,
			w->r, w->ms, w->busy, w->wb, wsspill[i] != nil ? wsspill[i][0] : 0);
		intrputs(b);
	}
}
