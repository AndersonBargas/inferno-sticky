/*
 * Shim do WiFi (parte 1): a vtable `wifi_osi_funcs_t` e as primitivas que
 * o blob da Espressif chama de volta.
 *
 * Contexto (docs/wifi-recon.md e docs/port-plan.md §69/§70): o blob de
 * WiFi do IDF nao importa FreeRTOS; TODO o SO que ele usa passa por uma
 * vtable de 120 slots (480 B) registrada por `wifi_osi_funcs_register()`,
 * que vive dentro do blob.  Este arquivo implementa os slots.
 *
 * Regras que valem para tudo aqui:
 *
 *  1. Nada aqui pode bloquear.  As funcoes sao chamadas pelo blob de
 *     dentro de uma janela de registrador rotacionada (o `callx8` do
 *     blob -> o nosso trampolim em osi_stubs.S faz `entry`), e o
 *     `setlabel/gotolabel` do Inferno nao salva WINDOWBASE: uma troca de
 *     processo ali corromperia os registradores.  `_semphr_take` e
 *     `_queue_recv` com espera devolvem falha e logam uma vez; o bloqueio
 *     de verdade e' o item de Fase B (junto com o spill/restore de todas
 *     as janelas no chaveamento, ver §70.8).
 *  2. Nada aqui pode chamar print() de ISR (o `fmtl` do print e' um lock
 *     que o processo interrompido pode estar segurando).  As mensagens
 *     passam por `wlog`, que usa `intrputs` quando PS.INTLEVEL != 0.
 *  3. Os ponteiros que o blob passa (semafaros, filas, timers) sao
 *     nossos: validate-os por magic antes de usar, para que um ponteiro
 *     errado vire uma linha de log em vez de um fault sem MMU.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"
#include "osi.h"

/* ---- valores do IDF que o blob devolve/compara ---------------------- */
enum {
	ESP_OK			= 0,
	ESP_FAIL		= -1,
	ESP_ERR_INVALID_ARG	= 0x102,
	ESP_ERR_INVALID_STATE	= 0x103,
	ESP_ERR_NVS_NOT_FOUND	= 0x1102,
	ESP_ERR_NVS_NO_FREE_PAGES = 0x110b,

	MAXPRIO			= 25,		/* configMAX_PRIORITIES do IDF */
	MS2TICK			= 10,		/* HZ=100: 1 tick = 10 ms */
};

/* ---- estruturas do nosso lado --------------------------------------- */
enum {
	SEMMAGIC	= 0x53454d31,	/* 'SEM1' */
	QMAGIC		= 0x514d5347,	/* 'QMSG' */
	EGMAGIC		= 0x45564752,	/* 'EVGR' */
	TMMAGIC		= 0x54494d52,	/* 'TIMR' */
	SLEEPMAGIC	= 0x534c4b31,	/* 'SLK1' */
};

typedef struct Sem Sem;
struct Sem {
	int	magic;
	int	max;
	int	cnt;
	int	recursive;
	Proc	*owner;
	int	depth;
	int	warned;
	Rendez	r;		/* quem espera no take/lock (Fase C) */
};

typedef struct Q Q;
struct Q {
	int	magic;
	int	n;		/* capacidade */
	int	isz;		/* tamanho do item */
	int	cnt;
	int	head;
	int	tail;
	uchar	*buf;
	int	warned;
	Rendez	r;		/* a ppTask dorme aqui (Fase C) */
};

typedef struct EG EG;
struct EG {
	int	magic;
	uint	bits;
	int	warned;
	Rendez	r;
};

typedef struct Tsem Tsem;
struct Tsem {
	Proc	*p;
	void	*sem;
	Tsem	*next;
};

/* NVS em RAM (volatil; a gravacao na particao e' Fase B) */
typedef struct NvsEnt NvsEnt;
struct NvsEnt {
	int	used;
	uint	handle;
	char	key[20];
	int	len;
	void	*val;
};

enum {
	NNVS		= 24,
	NVSMAXBLOB	= 4096,
	NVSBUDGET	= 24 * 1024,
};

static NvsEnt	nvstab[NNVS];
static int	nvsbytes;
static int	nvsnext = 1;

/* wifi/osi_block.c: bloqueio de verdade (janelas salvas/restauradas) */
extern int	wifi_block(Rendez*, int(*)(void*), void*, uint);
extern void	wifi_blocktest(void);
extern void	wifi_delay(uint);
extern void	wifi_timer_start(void);
extern int	wifi_block_count, wifi_block_wakes;
extern int	wifi_getwb(void);
extern int	wifi_wsave_prepare(void);
extern int	wifi_wsave_enter(void);
extern void	wifi_wsave_leave(void);
extern int	wifi_getws(void);

static Tsem	*tsems;
static int	osi_initdone;
static uint	osi_stubseen[(WIFI_OSI_NSLOTS + 31) / 32];
static int	osi_logwarn[(WIFI_OSI_NSLOTS + 31) / 32];

int		wifi_osi_lastslot = -1;

/* ---- log ------------------------------------------------------------ */
static int
inisr(void)
{
	return (intrgetps() & 0xf) != 0;
}

void
wifi_osi_log(char *fmt, ...)
{
	char buf[220];
	va_list ap;

	va_start(ap, fmt);
	vseprint(buf, buf + sizeof buf - 2, fmt, ap);
	va_end(ap);
	if(inisr()){
		intrputs("[wifi] ");
		intrputs(buf);
		intrputs("\n");
	}else{
		print("[wifi] %s\n", buf);
	}
}

/* loga uma vez por slot */
static void
warnonce(int slot, char *msg)
{
	int w;
	uint bit;

	if(slot < 0 || slot >= WIFI_OSI_NSLOTS)
		return;
	bit = 1U << (slot & 31);
	w = slot >> 5;
	if(osi_logwarn[w] & bit)
		return;
	osi_logwarn[w] |= bit;
	wifi_osi_log("slot %d %s: %s", slot, wifi_osi_name[slot], msg);
}

/*
 * wakeup() from inside a blob call (a slot of the vtable): no preemption
 * in the unlock, see nopreempt in port/taslock.c.  The cftunnel run
 * faulted with code 0x40 (window spill table) returning from
 * _queue_send_from_isr: the wakeup in q_push had switched processes
 * under pp_post's windowed frames.
 */
extern int	nopreempt;

static void
wwakeup(Rendez *r)
{
	int s;

	s = splhi();
	nopreempt++;
	wakeup(r);
	nopreempt--;
	splx(s);
}

/* ---- ponte para a ROM (ABI windowed) -------------------------------- */
extern ulong psram_romcall(void *fn, ulong *args, ulong *save);

/*
 * Chama uma funcao do blob/ROM (windowed) a partir do kernel (call0).
 * psram_romcall monta o quadro: 6 argumentos em a10..a15, os demais em
 * 0(a1).. e marca a janela do chamador viva (ver l.s e §69.4).
 */
ulong
wifi_callw(void *fn, ulong *args)
{
	ulong save[4], r;
	int took;

	/* a window slot of its own for whoever calls (osi_block.c) */
	took = wifi_wsave_enter();
	r = psram_romcall(fn, args, save);
	if(took)
		wifi_wsave_leave();
	return r;
}

/* ---- heap ----------------------------------------------------------- */
void*
osi_malloc(ulong n)
{
	void *p;

	if(n == 0)
		n = 1;
	p = malloc(n);
	if(p == nil)
		wifi_osi_log("heap: malloc(%lud) failed", n);
	return p;
}

/*
 * Internal (DRAM) allocations: the blob's _malloc_internal & co.  IDF
 * gives these MALLOC_CAP_INTERNAL memory because the MAC's DMA
 * descriptors and the static RX buffers live there; our malloc() hands
 * out PSRAM (DRAM has ~24 KB free), and round 13 scanned 6 s with the
 * MAC receiving nothing.  A static DRAM arena with a first-fit free list;
 * if it runs out the allocation falls back to PSRAM, with a warning.
 */
enum {
	IARENA	= 16*1024,
	IHDR	= 8,		/* size word + magic word, keeps 8-byte alignment */
	IMAGIC	= 0x494e5452,	/* 'INTR' */
};
void*	osi_realloc(void*, ulong);
static uchar	iarena[IARENA] __attribute__((aligned(16)));
static ulong	iused;		/* bump pointer */
static ulong	*ifree;		/* free list: [0]=size [1]=next */
static ulong	iallocs, ifallback, ipeak;

static int
isinternal(void *p)
{
	return (uchar*)p >= iarena && (uchar*)p < iarena + IARENA;
}

/*
 * The free list is kept in address order so neighbours coalesce, and a
 * block is split when the rest is worth keeping.  The first version had
 * neither: a freed 1 KB block went whole to the next 64 B request and a
 * run of small frees could never serve a larger one, so the arena crept
 * up until it was full and the MAC's buffers fell back to PSRAM, which it
 * cannot DMA (the cftunnel link died after ~45 min, at 15872/16384).
 */
static ulong	ifreebytes;

static void
ifreeinsert(ulong *h)
{
	ulong **pp, *prev, *nx;

	prev = nil;
	for(pp = &ifree; *pp != nil && *pp < h; pp = (ulong**)&(*pp)[1])
		prev = *pp;
	nx = *pp;
	h[1] = (ulong)nx;
	*pp = h;
	ifreebytes += h[0] + IHDR;
	/* merge with the next block */
	if(nx != nil && (uchar*)h + IHDR + h[0] == (uchar*)nx){
		h[0] += IHDR + nx[0];
		h[1] = nx[1];
	}
	/* merge with the previous block */
	if(prev != nil && (uchar*)prev + IHDR + prev[0] == (uchar*)h){
		prev[0] += IHDR + h[0];
		prev[1] = h[1];
		h = prev;
	}
	/* a free block at the top goes back to the bump area */
	if((uchar*)h + IHDR + h[0] == iarena + iused){
		for(pp = &ifree; *pp != h; pp = (ulong**)&(*pp)[1])
			;
		*pp = (ulong*)h[1];
		ifreebytes -= IHDR + h[0];
		iused = (uchar*)h - iarena;
	}
}

void*
osi_malloc_internal(ulong n)
{
	ulong *h, *r, **pp;
	int x;

	if(n == 0)
		n = 1;
	n = (n + 7) & ~7UL;
	x = splhi();
	for(pp = &ifree; *pp != nil; pp = (ulong**)&(*pp)[1])
		if((*pp)[0] >= n){
			h = *pp;
			ifreebytes -= IHDR + h[0];
			if(h[0] >= n + IHDR + 16){
				/* split: the tail stays free, in h's place */
				r = (ulong*)((uchar*)h + IHDR + n);
				r[0] = h[0] - n - IHDR;
				r[1] = h[1];
				*pp = r;
				ifreebytes += IHDR + r[0];
				h[0] = n;
			}else
				*pp = (ulong*)h[1];
			h[1] = IMAGIC;
			splx(x);
			iallocs++;
			return h + 2;
		}
	if(iused + IHDR + n <= IARENA){
		h = (ulong*)(iarena + iused);
		iused += IHDR + n;
		if(iused > ipeak)
			ipeak = iused;
		h[0] = n;
		h[1] = IMAGIC;
		splx(x);
		iallocs++;
		if(iallocs <= 40)
			wifi_osi_log("heap: internal %lud B at %p (arena %lud/%d)",
				n, h + 2, iused, IARENA);
		return h + 2;
	}
	splx(x);
	ifallback++;
	if(ifallback <= 8 || (ifallback & 255) == 0)
		wifi_osi_log("heap: internal arena full (%lud/%d, %lud free in fragments), "
			"%lud B go to PSRAM (%lud times)",
			iused, IARENA, ifreebytes, n, ifallback);
	return osi_malloc(n);
}

void*
osi_calloc_internal(ulong n, ulong sz)
{
	void *p;

	p = osi_malloc_internal(n * sz);
	if(p != nil)
		memset(p, 0, n * sz);
	return p;
}

void*
osi_zalloc_internal(ulong n)
{
	return osi_calloc_internal(1, n);
}

void*
osi_realloc_internal(void *p, ulong n)
{
	void *q;
	ulong old;

	if(p == nil)
		return osi_malloc_internal(n);
	if(!isinternal(p))
		return osi_realloc(p, n);
	old = ((ulong*)p)[-2];
	if(n <= old)
		return p;
	q = osi_malloc_internal(n);
	if(q != nil){
		memmove(q, p, old);
		osi_free(p);
	}
	return q;
}

void
osi_free(void *p)
{
	ulong *h;
	int x;

	if(p == nil)
		return;
	if(isinternal(p)){
		h = (ulong*)p - 2;
		if(h[1] != IMAGIC){
			wifi_osi_log("heap: invalid internal free %p", p);
			return;
		}
		x = splhi();
		ifreeinsert(h);
		splx(x);
		return;
	}
	free(p);
}

void*
osi_calloc(ulong n, ulong sz)
{
	void *p;

	if(n == 0 || sz == 0)
		return osi_malloc(1);
	p = mallocz(n * sz, 1);
	if(p == nil)
		wifi_osi_log("heap: calloc(%lud,%lud) failed", n, sz);
	return p;
}

void*
osi_realloc(void *p, ulong n)
{
	void *q;

	if(p == nil)
		return osi_malloc(n);
	if(n == 0){
		osi_free(p);
		return nil;
	}
	q = realloc(p, n);
	if(q == nil)
		wifi_osi_log("heap: realloc(%p,%lud) failed", p, n);
	return q;
}

void*
osi_zalloc(ulong n)
{
	return osi_calloc(1, n);
}

uint
osi_get_free_heap_size(void)
{
	/* o pool do Inferno nao publica um "livre" incremental; o numero
	 * so' e' usado para log pelo blob (nunca chamado no caminho). */
	return 64 * 1024;
}

/* ---- aleatorio ------------------------------------------------------ */
uint
osi_rand(void)
{
	uchar b[4];

	randomread(b, sizeof b);
	return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint)b[3] << 24);
}

ulong
osi_random(void)
{
	return osi_rand();
}

int
osi_get_random(uchar *buf, ulong len)
{
	if(buf == nil)
		return ESP_ERR_INVALID_ARG;
	randomread(buf, len);
	return ESP_OK;
}

/* ---- tempo ---------------------------------------------------------- */
vlong
osi_esp_timer_get_time(void)
{
	/* 64 bits: the blob takes this clock for monotonic, and clockus()
	 * goes back to 0 every 71.6 min */
	return (vlong)clockus64();
}

uint
osi_log_timestamp(void)
{
	return (uint)(clockus64() / 1000);
}

uint
osi_slowclk_cal_get(void)
{
	/* clk_ll_rtc_slow_load_cal() do IDF: Q16 de us por ciclo do RTC
	 * lento.  436.906 = 6,6667 us/ciclo (RTC de 150 kHz). */
	return 436906;
}

/*
 * os_get_time: preenche struct timeval { long tv_sec, tv_usec } com o
 * uptime (o relogio de parede do Inferno ainda nao chega ao blob).
 */
typedef struct Timeval Timeval;
struct Timeval {
	long	tv_sec;
	long	tv_usec;
};

int
osi_get_time(void *t)
{
	Timeval *tv = t;
	uvlong us;

	if(tv == nil)
		return ESP_ERR_INVALID_ARG;
	us = clockus64();
	tv->tv_sec = us / 1000000;
	tv->tv_usec = us % 1000000;
	return ESP_OK;
}

/* ---- interrupcao ---------------------------------------------------- */
int
osi_is_from_isr(void)
{
	return inisr();
}

ulong
osi_wifi_int_disable(void *mux)
{
	USED(mux);
	return splhi();
}

void
osi_wifi_int_restore(void *mux, uint tmp)
{
	USED(mux);
	splx(tmp);
}

void
osi_set_intr(int cpu, uint source, uint num, int prio)
{
	USED(cpu);
	if(intrroute((int)source, (int)num) < 0)
		wifi_osi_log("set_intr: source %d -> line %d failed", source, num);
	else if(num != 0 && num != 4)
		wifi_osi_log("set_intr: source %d on line %d (prio %d)", source, num, prio);
	/* a prio nao e' configuravel no Xtensa: o nivel vem do core-isa.h.
	 * O blob usa 1 para MAC/BB e e' o unico nivel que atendemos. */
}

void
osi_clear_intr(uint source, uint num)
{
	USED(source);
	intrclear((int)num, 0);
}

/*
 * _set_isr(n, f, arg): o blob registra o handler da linha `n`.  Guardamos
 * o par (f,arg) na tabela do intr.c SEM ligar a linha no INTENABLE (quem
 * liga e' `_ints_on`, como no IDF).  O handler do blob e' windowed e tem
 * assinatura void f(void *arg); o dispatcher do kernel chama
 * void f(Ureg*, void*), entao a chamada passa por `wifi_isr_call`.
 */
void (*wifi_osi_isr[32])(void*);
void *wifi_osi_israrg[32];

static void wifi_osi_isr_line(Ureg*, void*);

/* chamado pelo dispatcher de nivel 1 quando a linha tem handler do blob */
void
wifi_osi_isr_dispatch(int line)
{
	void (*f)(void*) = wifi_osi_isr[line];

	if(f == nil)
		return;
	/* f e' windowed: call0 -> callx8 (o mesmo caminho do psram_romcall).
	 * 1 argumento em a10. */
	ulong a[6];

	memset(a, 0, sizeof a);
	a[0] = (ulong)wifi_osi_israrg[line];
	wifi_callw((void*)f, a);
}

static void
wifi_osi_isr_line(Ureg *ur, void *arg)
{
	USED(ur);
	wifi_osi_isr_dispatch((int)(ulong)arg);
}

void
osi_set_isr(int n, void *f, void *arg)
{
	if(n < 0 || n >= 32){
		wifi_osi_log("set_isr: line %d outside the table", n);
		return;
	}
	wifi_osi_isr[n] = (void(*)(void*))f;
	wifi_osi_israrg[n] = arg;
	intrsethandler(n, wifi_osi_isr_line, (void*)(ulong)n);
}

void
osi_ints_on(uint mask)
{
	int i;

	for(i = 0; i < 32; i++)
		if((mask & (1U << i)) != 0 && wifi_osi_isr[i] != nil)
			intrclear(i, 0);
	ints_on(mask);
}

void
osi_ints_off(uint mask)
{
	ints_off(mask);
}

void
osi_task_yield_from_isr(void)
{
	/* nao ha troca de contexto de ISR enquanto o blob roda numa janela
	 * rotacionada (ver comentario do topo); so' anotamos. */
	warnonce(12, "yield_from_isr: ignored (no preemption inside a window)");
}

/* ultima fila em que a ppTask dormiu (so' para o autoteste do wake) */
void		*wifi_lastq;
Rendez		*wifi_lastrendez;

/* ---- predicados do bloqueio (Fase C) -------------------------------- */
static int
sem_avail(void *a)
{
	Sem *s = a;

	return s->magic == SEMMAGIC && s->cnt > 0;
}

static int
q_avail(void *a)
{
	Q *q = a;

	return q->magic == QMAGIC && q->cnt > 0;
}

static int
eg_avail(void *a)
{
	EG *e = a;

	return e->magic == EGMAGIC && e->bits != 0;
}

/* ---- semaforos, mutexes -------------------------------------------- */
static Sem*
sem_new(int max, int init, int recursive)
{
	Sem *s;

	s = osi_malloc(sizeof *s);
	if(s == nil)
		return nil;
	memset(s, 0, sizeof *s);
	s->magic = SEMMAGIC;
	s->max = max;
	s->cnt = init;
	s->recursive = recursive;
	return s;
}

void*
osi_semphr_create(uint max, uint init)
{
	return sem_new((int)max, (int)init, 0);
}

void*
osi_mutex_create(void)
{
	return sem_new(1, 1, 0);
}

void*
osi_recursive_mutex_create(void)
{
	return sem_new(1, 1, 1);
}

void
osi_semphr_delete(void *v)
{
	Sem *s = v;

	if(s == nil)
		return;
	if(s->magic != SEMMAGIC){
		wifi_osi_log("semphr_delete: %p is not one of our semaphores", v);
		return;
	}
	s->magic = 0;
	osi_free(s);
}

void
osi_mutex_delete(void *v)
{
	osi_semphr_delete(v);
}

/* the count changes with interrupts off: the blob gives from the MAC
 * interrupt (see q_push) */
static int
sem_trytake(Sem *s)
{
	int x, ok;

	x = splhi();
	ok = s->cnt > 0;
	if(ok)
		s->cnt--;
	splx(x);
	return ok;
}

int
osi_semphr_take(void *v, uint ticks)
{
	Sem *s = v;

	if(s == nil || s->magic != SEMMAGIC){
		wifi_osi_log("semphr_take: %p invalido (slot %d)", v, wifi_osi_lastslot);
		return 0;
	}
	if(sem_trytake(s))
		return 1;
	if(ticks == 0 || up == nil){
		if(!s->warned){
			s->warned = 1;
			wifi_osi_log("semphr_take(%p, %lud ticks): no process "
				"context; returns 0", v, (ulong)ticks);
		}
		return 0;
	}
	/* bloqueia de verdade (Fase C): o processo dorme e a janela de
	 * registrador do blob e' salva/restaurada por wifi_block() */
	if(wifi_block(&s->r, sem_avail, s, ticks) && sem_trytake(s))
		return 1;
	return 0;
}

int
osi_semphr_give(void *v)
{
	Sem *s = v;
	int x;

	if(s == nil)		/* o blob zera o handle apos o handshake */
		return 0;
	if(s->magic != SEMMAGIC){
		wifi_osi_log("semphr_give: %p invalido", v);
		return 0;
	}
	x = splhi();
	if(s->cnt < s->max)
		s->cnt++;
	splx(x);
	wwakeup(&s->r);
	return 1;
}

int
osi_mutex_lock(void *v)
{
	Sem *s = v;

	if(s == nil || s->magic != SEMMAGIC){
		wifi_osi_log("mutex_lock: %p invalido (slot %d)", v, wifi_osi_lastslot);
		return 0;
	}
	if(s->recursive && s->owner == up){
		s->depth++;
		return 1;
	}
	if(s->cnt > 0){
		s->cnt = 0;
		s->owner = up;
		s->depth = 1;
		return 1;
	}
	if(up == nil || up == s->owner)
		return 0;
	if(wifi_block(&s->r, sem_avail, s, ~0UL) && s->cnt > 0){
		s->cnt = 0;
		s->owner = up;
		s->depth = 1;
		return 1;
	}
	if(!s->warned){
		s->warned = 1;
		wifi_osi_log("mutex_lock(%p): already taken (owner %p); returns 0",
			v, s->owner);
	}
	return 0;
}

int
osi_mutex_unlock(void *v)
{
	Sem *s = v;

	if(s == nil || s->magic != SEMMAGIC){
		wifi_osi_log("mutex_unlock: %p invalido", v);
		return 0;
	}
	if(s->recursive){
		if(s->owner != up){
			wifi_osi_log("mutex_unlock(%p): owner %p, chamador %p",
				v, s->owner, up);
			return 0;
		}
		if(--s->depth > 0)
			return 1;
	}
	s->owner = nil;
	s->cnt = 1;
	wwakeup(&s->r);
	return 1;
}

void*
osi_spin_lock_create(void)
{
	int *p;

	p = osi_malloc(sizeof *p);
	if(p != nil)
		*p = 0;
	return p;
}

void
osi_spin_lock_delete(void *p)
{
	osi_free(p);
}

/* semaforo por processo (o `_wifi_thread_semphr_get` do IDF usa TLS) */
void*
osi_wifi_thread_semphr_get(void)
{
	Tsem *t;
	Sem *s;

	for(t = tsems; t != nil; t = t->next)
		if(t->p == up)
			return t->sem;
	s = sem_new(1, 0, 0);
	if(s == nil)
		return nil;
	t = osi_malloc(sizeof *t);
	if(t == nil){
		osi_free(s);
		return nil;
	}
	t->p = up;
	t->sem = s;
	t->next = tsems;
	tsems = t;
	return s;
}

/* ---- filas --------------------------------------------------------- */
static Q*
q_new(int n, int isz)
{
	Q *q;

	if(n <= 0 || isz <= 0){
		wifi_osi_log("queue_create: len=%d item=%d invalido", n, isz);
		return nil;
	}
	q = osi_malloc(sizeof *q);
	if(q == nil)
		return nil;
	memset(q, 0, sizeof *q);
	q->buf = osi_malloc((ulong)n * isz);
	if(q->buf == nil){
		osi_free(q);
		return nil;
	}
	q->magic = QMAGIC;
	q->n = n;
	q->isz = isz;
	return q;
}

void*
osi_queue_create(uint n, uint isz)
{
	return q_new((int)n, (int)isz);
}

void
osi_queue_delete(void *v)
{
	Q *q = v;

	if(q == nil)
		return;
	if(q->magic != QMAGIC){
		wifi_osi_log("queue_delete: %p is not one of our queues", v);
		return;
	}
	q->magic = 0;
	osi_free(q->buf);
	osi_free(q);
}

/*
 * `_wifi_create_queue` NAO devolve a fila: devolve um wrapper de 4 bytes
 * cujo primeiro campo e' o handle (wifi_static_queue_t do
 * esp_adapter.c do IDF).  O blob faz `*(void**)wrapper` e usa esse valor
 * nas chamadas de _queue_*; devolver a fila direto fazia o blob passar
 * o magic 'QMSG' como ponteiro (fault no primeiro _queue_send).
 */
typedef struct Wqueue Wqueue;
struct Wqueue {
	void	*handle;
};

void*
osi_wifi_create_queue(int n, int isz)
{
	Wqueue *w;
	void *q;

	q = q_new(n, isz);
	if(q == nil)
		return nil;
	w = osi_malloc(sizeof *w);
	if(w == nil){
		osi_queue_delete(q);
		return nil;
	}
	w->handle = q;
	return w;
}

void
osi_wifi_delete_queue(void *v)
{
	Wqueue *w = v;

	if(w == nil)
		return;
	osi_queue_delete(w->handle);
	osi_free(w);
}

/*
 * The blob posts to these queues from the MAC interrupt
 * (_queue_send_from_isr, real interrupts with WIFIINT=1) while ppTask
 * and the wifi task push and pop from process context.  head, tail and
 * cnt must change together, with interrupts off: an interrupt between
 * the copy and the `cnt--' of a pop (or the `cnt++' of a push) lost its
 * update, and a later pop handed the blob the same item again.  The
 * blob then freed the same event twice: `panic: alloc:D2B ... in free
 * blk' from _free, 41 min into the first long run with modem sleep,
 * which raises the interrupt rate a lot (about 10 PHY wakes a second).
 */
static int
q_push(Q *q, void *item, int front)
{
	uchar *slot;
	int x;

	x = splhi();
	if(q->cnt >= q->n){
		splx(x);
		return 0;
	}
	if(front){
		q->head = (q->head + q->n - 1) % q->n;
		slot = q->buf + q->head * q->isz;
	}else{
		slot = q->buf + q->tail * q->isz;
		q->tail = (q->tail + 1) % q->n;
	}
	memmove(slot, item, q->isz);
	q->cnt++;
	splx(x);
	wwakeup(&q->r);
	return 1;
}

static int
q_pop(Q *q, void *item)
{
	uchar *slot;
	int x;

	x = splhi();
	if(q->cnt <= 0){
		splx(x);
		return 0;
	}
	slot = q->buf + q->head * q->isz;
	memmove(item, slot, q->isz);
	q->head = (q->head + 1) % q->n;
	q->cnt--;
	splx(x);
	return 1;
}

int
osi_queue_send(void *v, void *item, uint ticks)
{
	Q *q = v;

	if(q == nil || q->magic != QMAGIC){
		wifi_osi_log("queue_send: %p invalido", v);
		return 0;
	}
	if(q_push(q, item, 0))
		return 1;
	if(ticks != 0 && !q->warned){
		q->warned = 1;
		wifi_osi_log("queue_send(%p): full (blocking not implemented)",
			v);
	}
	return 0;
}

int
osi_queue_send_front(void *v, void *item, uint ticks)
{
	Q *q = v;

	USED(ticks);
	if(q == nil || q->magic != QMAGIC){
		wifi_osi_log("queue_send_front: %p invalido", v);
		return 0;
	}
	return q_push(q, item, 1);
}

int
osi_queue_send_from_isr(void *v, void *item, void *hptw)
{
	Q *q = v;

	if(hptw != nil)
		*(int*)hptw = 0;		/* pdFALSE: nao precisa de yield */
	if(q == nil || q->magic != QMAGIC)
		return 0;
	return q_push(q, item, 0);
}

int
osi_queue_recv(void *v, void *item, uint ticks)
{
	Q *q = v;

	if(q == nil || q->magic != QMAGIC){
		wifi_osi_log("queue_recv: %p invalido", v);
		return 0;
	}
	if(q_pop(q, item))
		return 1;
	if(ticks == 0 || up == nil)
		return 0;
	wifi_lastq = q;
	wifi_lastrendez = &q->r;
	if(wifi_block(&q->r, q_avail, q, ticks) && q_pop(q, item))
		return 1;
	if(!q->warned){
		q->warned = 1;
		wifi_osi_log("queue_recv(%p): timeout with no item", v);
	}
	return 0;
}

uint
osi_queue_msg_waiting(void *v)
{
	Q *q = v;

	if(q == nil || q->magic != QMAGIC)
		return 0;
	return q->cnt;
}

/* ---- event groups -------------------------------------------------- */
void*
osi_event_group_create(void)
{
	EG *e;

	e = osi_malloc(sizeof *e);
	if(e == nil)
		return nil;
	memset(e, 0, sizeof *e);
	e->magic = EGMAGIC;
	return e;
}

void
osi_event_group_delete(void *v)
{
	EG *e = v;

	if(e == nil)
		return;
	if(e->magic != EGMAGIC){
		wifi_osi_log("event_group_delete: %p invalido", v);
		return;
	}
	e->magic = 0;
	osi_free(e);
}

uint
osi_event_group_set_bits(void *v, uint bits)
{
	EG *e = v;

	if(e == nil || e->magic != EGMAGIC){
		wifi_osi_log("event_group_set_bits: %p invalido", v);
		return 0;
	}
	e->bits |= bits;
	wwakeup(&e->r);
	return e->bits;
}

uint
osi_event_group_clear_bits(void *v, uint bits)
{
	EG *e = v;

	if(e == nil || e->magic != EGMAGIC){
		wifi_osi_log("event_group_clear_bits: %p invalido", v);
		return 0;
	}
	e->bits &= ~bits;
	return e->bits;
}

uint
osi_event_group_wait_bits(void *v, uint want, int clearonxit,
			  int waitall, uint ticks)
{
	EG *e = v;
	uint cur;

	if(e == nil || e->magic != EGMAGIC){
		wifi_osi_log("event_group_wait_bits: %p invalido", v);
		return 0;
	}
	cur = e->bits;
	if(waitall ? ((cur & want) == want) : ((cur & want) != 0)){
		if(clearonxit)
			e->bits &= ~want;
		return cur;
	}
	if(ticks != 0 && up != nil){
		if(wifi_block(&e->r, eg_avail, e, ticks)){
			cur = e->bits;
			if(waitall ? ((cur & want) == want) : ((cur & want) != 0)){
				if(clearonxit)
					e->bits &= ~want;
				return cur;
			}
		}
	}
	if(!e->warned){
		e->warned = 1;
		wifi_osi_log("event_group_wait_bits(%p, %ux): timeout; returns "
			"the current state", v, want);
	}
	return cur;
}

/* ---- tasks --------------------------------------------------------- */
/*
 * O blob cria UMA task (`ppTask`, via _task_create_pinned_to_core) e uma
 * fila.  `pp_create_task()` (libpp/pp.o) cria tambem um event group e um
 * semaforo e faz `_semphr_take(sem, portMAX_DELAY)` esperando o ppTask
 * sinalizar que subiu -- mas IGNORA o retorno do take, entao um timeout
 * imediato nao impede o init de completar.
 *
 * Fase B round 74: a criacao passa a devolver sucesso com um handle de
 * verdade (a tabela abaixo).  A task de verdade (kproc + entrada windowed
 * + bloqueio) vem em 74.x -- `wifi_tasks_run` diz se o kproc roda.
 */
typedef struct Wtask Wtask;
struct Wtask {
	int	used;
	int	magic;
	char	name[16];
	void	(*fn)(void*);
	void	*param;
	uint	stack;
	uint	prio;
	uint	core;
	int	req;		/* pediu kproc */
	Proc	*p;		/* kproc (nil = ainda nao rodou) */
	Rendez	r;
	Wtask	*next;
};

enum {
	TASKMAGIC	= 0x5441534b,	/* 'TASK' */
	NTASK		= 8,	/* the WiFi blob's tasks + the BLE controller's */
};

static Wtask	wtasks[NTASK];
static Wtask	*wifitasklist;

int		wifi_tasks_run;		/* 1 = kprocs criados (Fase C) */
static int	wifi_tasks_req;		/* a criacao foi pedida no boot */

/* handle -> Wtask (o blob guarda o que devolvemos em *_task_handle) */
static Wtask*
task_of(void *h)
{
	Wtask *t;

	for(t = wifitasklist; t != nil; t = t->next)
		if((void*)t == h && t->magic == TASKMAGIC)
			return t;
	return nil;
}

static Wtask*
task_new(void (*fn)(void*), char *name, uint stack, void *param, uint prio,
	 uint core)
{
	Wtask *t;
	int i;

	for(i = 0; i < NTASK; i++)
		if(!wtasks[i].used)
			break;
	if(i == NTASK){
		wifi_osi_log("task_create: table full (%d)", NTASK);
		return nil;
	}
	t = &wtasks[i];
	memset(t, 0, sizeof *t);
	t->used = 1;
	t->magic = TASKMAGIC;
	t->fn = fn;
	t->param = param;
	t->stack = stack;
	t->prio = prio;
	t->core = core;
	if(name != nil)
		strncpy(t->name, name, sizeof t->name - 1);
	t->next = wifitasklist;
	wifitasklist = t;
	return t;
}

static void
task_free(Wtask *t)
{
	Wtask **l;

	for(l = &wifitasklist; *l != nil; l = &(*l)->next)
		if(*l == t){
			*l = t->next;
			break;
		}
	t->magic = 0;
	t->used = 0;
}

static int
never(void *a)
{
	USED(a);
	return 0;
}

static void
wifi_task_proc(void *arg)
{
	Wtask *t = arg;
	ulong a[6];

	t->p = up;
	/*
	 * Above Dis (PriNormal), as the blob's FreeRTOS priorities (23 and
	 * up) ask: without clock preemption a ready ppTask/wifi task runs at
	 * Dis's next unlock (anyhigher() in unlock) and not at its next
	 * sleep.  With both at PriNormal, LAN pings took 90-200 ms while
	 * the remote wm ran (11 ms with Dis idle).
	 */
	setpri(PriHi);
	/* a Wsave tem que existir antes de entrar no blob: o hook do
	 * sched() nao pode alocar no meio da cadeia windowed */
	wifi_wsave_prepare();
	wifi_osi_log("task %s: kproc %p running (kernel stack, %d B, "
		"wb=%d ws=0x%x)", t->name, up, KSTACK, wifi_getwb(), wifi_getws());
	memset(a, 0, sizeof a);
	a[0] = (ulong)t->param;
	/* a funcao da task do blob: windowed, chamada de call0 pelo
	 * psram_romcall (janela 0 -> 2).  Ela nao retorna (laco da ppTask);
	 * se retornar, o kproc fica dormindo em vez de queimar CPU. */
	wifi_callw((void*)t->fn, a);
	wifi_osi_log("task %s: the blob function returned", t->name);
	for(;;)
		sleep(&t->r, never, nil);
}

static void
task_start(Wtask *t)
{
	if(t->p != nil || !t->used)
		return;
	t->req = 0;
	kproc(t->name, wifi_task_proc, t, 0);
}

void
wifi_task_dump(void)
{
	Wtask *t;

	for(t = wifitasklist; t != nil; t = t->next)
		if(t->p != nil)
			wifi_osi_log("task %s: proc %p state %d pc=%p "
				"pri=%d", t->name, t->p, t->p->state,
				(void*)t->p->pc, t->p->pri);
}

/*
 * Chamada do kdemoproc (main.c) depois que o scheduler existe: cria os
 * kprocs que o blob pediu no boot (a ppTask) e o kproc dos timers.
 */
void
wifi_start_tasks(void)
{
	Wtask *t;

	if(wifi_tasks_run)
		return;
	wifi_tasks_run = 1;
	for(t = wifitasklist; t != nil; t = t->next)
		if(t->req)
			task_start(t);
	wifi_timer_start();
}

int
osi_task_create_pinned(void *fn, char *name, uint stack, void *param,
		       uint prio, void *handle, uint core)
{
	Wtask *t;

	t = task_new((void(*)(void*))fn, name, stack, param, prio, core);
	if(t == nil){
		if(handle != nil)
			*(void**)handle = nil;
		return 0;		/* pdFAIL */
	}
	if(handle != nil)
		*(void**)handle = t;
	/*
	 * A Fase C cria o kproc de verdade.  No boot (`up == nil`) ainda
	 * nao ha scheduler: a criacao fica pedida e `wifi_start_tasks()`
	 * (chamada do kdemoproc, ver main.c) cria o kproc depois.  O blob
	 * usa o handle na hora; so' o `p` muda.
	 */
	t->req = 1;
	wifi_tasks_req = 1;
	if(up != nil)
		task_start(t);
	wifi_osi_log("task %s: %d B, prio %d, core %d%s",
		t->name, (int)stack, (int)prio, (int)core,
		t->p != nil ? " (kproc created)" : " (kproc deferred until the scheduler)");
	return 1;			/* pdPASS */
}

int
osi_task_create(void *fn, char *name, uint stack, void *param, uint prio,
		void *handle)
{
	return osi_task_create_pinned(fn, name, stack, param, prio, handle, 0);
}

void
osi_task_delete(void *handle)
{
	Wtask *t;

	t = task_of(handle);
	if(t == nil){
		warnonce(38, "task_delete: unknown handle");
		return;
	}
	wifi_osi_log("task %s: delete", t->name);
	task_free(t);
}

/*
 * `_task_delay(ticks)`: o vTaskDelay do IDF.  Com processo e' um tsleep
 * de verdade (o bloqueio salva/restaura a janela, ver wi_block.c); no
 * contexto de boot so' nao faz nada, como antes.
 */
void
osi_task_delay(uint ticks)
{
	if(ticks == 0)
		return;
	if(up == nil){
		warnonce(39, "task_delay at boot: no process");
		return;
	}
	wifi_delay(ticks);
}

int
osi_task_ms_to_tick(uint ms)
{
	int t;

	t = (int)(ms / MS2TICK);
	return t > 0 ? t : 1;
}

/*
 * Qual e' a "task atual" para o blob.
 *
 * O blob decide onde processar um ioctl por `current_task_is_wifi_task()`
 * (ieee80211_ioctl.o): se o chamador for a task do WiFi, o pedido e'
 * executado ALI (sincrono); se nao, vira mensagem para a fila da ppTask e
 * o chamador espera num semaforo.  Como a ppTask ainda nao roda, o modo
 * `wifi_impersonate` (WIFI>=3) faz todo processo se apresentar como a
 * unica task criada -- e' o "single-threaded bring-up": init, start e scan
 * rodam no processo que os chama, sem fila e sem bloqueio.
 */
int		wifi_impersonate = 1;

void*
osi_task_get_current(void)
{
	Wtask *t;

	for(t = wifitasklist; t != nil; t = t->next)
		if(t->p != nil && t->p == up)
			return t;
	if(wifi_impersonate){
		for(t = wifitasklist; t != nil; t = t->next)
			if(t->used)
				return t;
	}
	return up;
}

int
osi_task_get_max_priority(void)
{
	return MAXPRIO;
}

/* ---- event loop ---------------------------------------------------- */
static ulong	osi_evseen;
/*
 * No event loop: log the WiFi events the connect test cares about
 * (wifi_event_t, IDF 5.5) and remember the last ones.
 */
int	wifi_ev_connected, wifi_ev_disconnected, wifi_ev_reason, wifi_ev_scandone;
int	wifi_ev_beaconlost;	/* STA_BEACON_TIMEOUT count (wifi.c: power save guard) */
uchar	wifi_ev_bssid[6];	/* the AP of the last STA_CONNECTED */
int	wifi_ev_chan;

extern void	etherwifi_link(int);	/* etherwifi.c */
extern int	etherwifi_islink(void);
extern int	wifi_kicked;		/* wifi.c: wifikeep */
extern Rendez	wifi_keepr;

int
osi_event_post(char *base, int id, void *data, ulong size, uint ticks)
{
	uchar *d = data;

	USED(base, size, ticks);
	switch(id){
	case 1:		/* SCAN_DONE */
		wifi_ev_scandone++;
		break;
	case 4:		/* STA_CONNECTED: ssid[32] len bssid[6] channel authmode aid */
		if(d != nil){
			memmove(wifi_ev_bssid, d+33, 6);
			wifi_ev_chan = d[39];
		}
		wifi_ev_connected++;
		etherwifi_link(1);
		if(d != nil)
			wifi_osi_log("event: STA_CONNECTED \"%.*s\" channel %d authmode %d",
				d[32] > 32 ? 32 : d[32], (char*)d, d[39], *(int*)(d+40));
		break;
	case 5:		/* STA_DISCONNECTED: ssid[32] len bssid[6] reason rssi */
		wifi_ev_disconnected++;
		if(etherwifi_islink()){		/* lost, not an attempt that failed */
			etherwifi_link(0);
			wifi_kicked = 1;
			wwakeup(&wifi_keepr);
		}
		if(d != nil){
			wifi_ev_reason = d[39];
			if(wifi_ev_disconnected <= 8)
				wifi_osi_log("event: STA_DISCONNECTED reason %d rssi %d",
					d[39], (int)(signed char)d[40]);
		}
		break;
	case 21:	/* STA_BEACON_TIMEOUT */
		wifi_ev_beaconlost++;
		wifi_osi_log("event: STA_BEACON_TIMEOUT");
		break;
	default:
		if(id < 32 && !(osi_evseen & (1UL<<id))){
			osi_evseen |= 1UL<<id;
			wifi_osi_log("event: id %d", id);
		}
	}
	return ESP_OK;
}

/* ---- NVS em RAM ---------------------------------------------------- */
static NvsEnt*
nvs_find(uint handle, char *key)
{
	int i;

	for(i = 0; i < NNVS; i++)
		if(nvstab[i].used && nvstab[i].handle == handle &&
		   strncmp(nvstab[i].key, key, sizeof nvstab[i].key) == 0)
			return &nvstab[i];
	return nil;
}

static int
nvs_put(uint handle, char *key, void *val, int len)
{
	NvsEnt *e;
	void *copy;

	if(key == nil || val == nil || len < 0)
		return ESP_ERR_INVALID_ARG;
	if(len > NVSMAXBLOB)
		return ESP_ERR_INVALID_ARG;
	e = nvs_find(handle, key);
	if(e == nil){
		int i;

		for(i = 0; i < NNVS; i++)
			if(!nvstab[i].used)
				break;
		if(i == NNVS){
			wifi_osi_log("nvs: table full (%d keys)", NNVS);
			return ESP_ERR_NVS_NO_FREE_PAGES;
		}
		e = &nvstab[i];
		memset(e, 0, sizeof *e);
		e->used = 1;
		e->handle = handle;
		strncpy(e->key, key, sizeof e->key - 1);
	}
	if(nvsbytes - e->len + len > NVSBUDGET){
		wifi_osi_log("nvs: %d B budget exceeded", NVSBUDGET);
		return ESP_ERR_NVS_NO_FREE_PAGES;
	}
	copy = osi_malloc(len);
	if(copy == nil)
		return ESP_ERR_NVS_NO_FREE_PAGES;
	if(e->val != nil)
		osi_free(e->val);
	memmove(copy, val, len);
	nvsbytes += len - e->len;
	e->val = copy;
	e->len = len;
	return ESP_OK;
}

static int
nvs_get(uint handle, char *key, void *out, int *len)
{
	NvsEnt *e;
	int n, want;

	e = nvs_find(handle, key);
	if(e == nil)
		return ESP_ERR_NVS_NOT_FOUND;
	n = e->len;
	if(len != nil){
		want = *len;
		*len = n;
		if(out == nil || want < n)
			return ESP_ERR_INVALID_ARG;
	}else if(out == nil)
		return ESP_ERR_INVALID_ARG;
	memmove(out, e->val, n);
	return ESP_OK;
}

int
osi_nvs_open(char *name, uint mode, uint *handle)
{
	USED(mode);
	if(name == nil || handle == nil)
		return ESP_ERR_INVALID_ARG;
	*handle = (uint)nvsnext++;
	/* o handle e' um contador: a "namespace" so' aparece no log */
	wifi_osi_log("nvs: open \"%s\" -> handle %d (RAM, volatil)", name, *handle);
	return ESP_OK;
}

void
osi_nvs_close(uint handle)
{
	USED(handle);
}

int
osi_nvs_commit(uint handle)
{
	USED(handle);
	return ESP_OK;			/* nada a gravar: a NVS e' RAM */
}

int
osi_nvs_erase_key(uint handle, char *key)
{
	NvsEnt *e;

	e = nvs_find(handle, key);
	if(e == nil)
		return ESP_ERR_NVS_NOT_FOUND;
	e->used = 0;
	nvsbytes -= e->len;
	if(e->val != nil)
		osi_free(e->val);
	e->val = nil;
	e->len = 0;
	return ESP_OK;
}

int
osi_nvs_set_i8(uint h, char *k, char v)		{ return nvs_put(h, k, &v, 1); }
int
osi_nvs_set_u8(uint h, char *k, uchar v)	{ return nvs_put(h, k, &v, 1); }
int
osi_nvs_set_u16(uint h, char *k, ushort v)	{ return nvs_put(h, k, &v, 2); }

int
osi_nvs_get_i8(uint h, char *k, char *out)
{
	int n = 1;

	return nvs_get(h, k, out, &n);
}

int
osi_nvs_get_u8(uint h, char *k, uchar *out)
{
	int n = 1;

	return nvs_get(h, k, out, &n);
}

int
osi_nvs_get_u16(uint h, char *k, ushort *out)
{
	int n = 2;

	return nvs_get(h, k, out, &n);
}

int
osi_nvs_set_blob(uint h, char *k, void *val, ulong len)
{
	return nvs_put(h, k, val, (int)len);
}

int
osi_nvs_get_blob(uint h, char *k, void *out, ulong *len)
{
	int n = 0;

	if(len != nil)
		n = (int)*len;
	return nvs_get(h, k, out, len != nil ? &n : nil);
}

/* ---- timers (ets_timer) -------------------------------------------- */
/*
 * Layout do ETSTimer do IDF (esp_rom/esp32s3/include/.../ets_sys.h):
 *   struct { ETSTimer *next; uint expire; uint period; void (*fn)(void*);
 *            void *arg; }
 * O blob aloca a struct; aqui so' guardamos os campos e mantemos uma
 * lista dos armados.  Quem dispara e' wifi_timer_poll(), chamado de um
 * kproc na Fase B (o callback e' windowed e roda fora de ISR).
 */
typedef struct ETSTimer ETSTimer;
struct ETSTimer {
	ETSTimer	*next;
	uint		expire;		/* us (monotonico) */
	uint		period;		/* us; 0 = one-shot */
	void		(*fn)(void*);
	void		*arg;
};

enum { NTIMER = 32 };

typedef struct Wtimer Wtimer;
struct Wtimer {
	ETSTimer	*t;
	uvlong		when;		/* us */
	int		used;
};

static Wtimer	wtimers[NTIMER];

static Wtimer*
wt_find(ETSTimer *t)
{
	int i;

	for(i = 0; i < NTIMER; i++)
		if(wtimers[i].used && wtimers[i].t == t)
			return &wtimers[i];
	return nil;
}

static void
wt_arm(ETSTimer *t, uvlong us, int repeat)
{
	Wtimer *w;
	int i;

	if(t == nil)
		return;
	w = wt_find(t);
	if(w == nil){
		for(i = 0; i < NTIMER; i++)
			if(!wtimers[i].used)
				break;
		if(i == NTIMER){
			warnonce(56, "timer: timer table full");
			return;
		}
		w = &wtimers[i];
		w->used = 1;
		w->t = t;
	}
	/*
	 * 64 bits here and in wifi_timer_poll.  With clockus(), a timer
	 * whose time fell past the counter's wrap (every 71.6 min) never
	 * fired, and one due right before it waited for the next turn.
	 */
	w->when = clockus64() + us;
	t->expire = (uint)w->when;
	t->period = repeat ? (uint)us : 0;
}

void
osi_timer_setfn(void *ptimer, void *fn, void *arg)
{
	ETSTimer *t = ptimer;

	if(t == nil)
		return;
	t->fn = (void(*)(void*))fn;
	t->arg = arg;
	t->period = 0;
}

void
osi_timer_arm(void *ptimer, uint ms, int repeat)
{
	wt_arm(ptimer, (uvlong)ms * 1000, repeat);
}

void
osi_timer_arm_us(void *ptimer, uint us, int repeat)
{
	wt_arm(ptimer, us, repeat);
}

void
osi_timer_disarm(void *ptimer)
{
	Wtimer *w;

	w = wt_find(ptimer);
	if(w != nil){
		w->used = 0;
		w->t = nil;
	}
	if(ptimer != nil)
		((ETSTimer*)ptimer)->period = 0;
}

void
osi_timer_done(void *ptimer)
{
	osi_timer_disarm(ptimer);
}

/*
 * Fase B: chamado de um kproc (nunca de ISR).  Dispara os vencidos
 * chamando o callback do blob pelo caminho windowed.
 */
void
wifi_timer_poll(void)
{
	int i;
	uvlong now;
	ulong a[6];

	now = clockus64();
	for(i = 0; i < NTIMER; i++){
		Wtimer *w = &wtimers[i];

		if(!w->used || w->when > now)
			continue;
		if(w->t->period != 0)
			w->when = now + w->t->period;
		else
			w->used = 0;
		if(w->t->fn != nil){
			memset(a, 0, sizeof a);
			a[0] = (ulong)w->t->arg;
			wifi_callw((void*)w->t->fn, a);
		}
	}
}

#ifdef FAULTTEST
/*
 * A timer of the blob, armed now, must fire on time.  When the clock is
 * less than 2 min from the end of its 32 bits of microseconds
 * (scripts/clocktest-qemu.py starts it there), the time is past that end.
 */
void
wifi_timertest(void)
{
	static ETSTimer t;	/* no function: firing it only frees the entry */
	uvlong t0;
	ulong left, us, took;

	left = -clockus();
	us = 2000000;
	if(left < 120*1000000)
		us += left;
	osi_timer_setfn(&t, nil, nil);
	t0 = clockus64();
	wt_arm(&t, us, 0);
	do{
		tsleep(&up->sleep, return0, nil, 20);
		wifi_timer_poll();
		took = clockus64() - t0;
	}while(wt_find(&t) != nil && took < us + 5000000);
	print("wifi: timertest %s (armed for %lud ms, %s after %lud ms)\n",
		wt_find(&t) == nil && took >= us ? "ok" : "FAILED", us/1000,
		wt_find(&t) == nil ? "fired" : "still waiting", took/1000);
	osi_timer_disarm(&t);
}
#endif

/* ---- PHY / clock / MAC (Fase B) ------------------------------------ */
/*
 * SYSCON do S3 (soc/esp32s3/register/soc/syscon_reg.h):
 *   SYSCON_WIFI_CLK_EN_REG = 0x60026014
 *     SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M = 0x78078F  (clock do WiFi+BT)
 *     SYSTEM_WIFI_CLK_PHY_EN_M         = 0x400000  (calibracao da PHY)
 *   SYSCON_WIFI_RST_EN_REG = 0x60026018
 *     SYSTEM_WIFIMAC_RST = BIT(2)
 *
 * No IDF o `_phy_enable` e' `esp_phy_enable(PHY_MODEM_WIFI)`:
 *   esp_phy_common_clock_enable()  -> WIFI_CLK_EN |= 0x78078F
 *   phy_module_enable()            -> WIFI_CLK_EN |= 0x400000 (+ RNG)
 *   register_chipv7_phy(init_data, cal_data, PHY_RF_CAL_FULL)
 * e o `_wifi_reset_mac` e' `periph_module_reset(PERIPH_WIFI_MODULE)`.
 */
enum {
	SYSCON_BASE	= 0x60026000,
	WIFI_CLK_EN	= 0x14,
	WIFI_RST_EN	= 0x18,
	CLK_BT_COMMON	= 0x78078F,
	CLK_PHY		= 0x400000,
	WIFIMAC_RST	= 1 << 2,
	WIFIBB_RST	= 1 << 0,
	FE_RST		= 1 << 1,

	/*
	 * RTC_CNTL: o dominio de energia do WiFi.  O S3 tem
	 * SOC_PM_MODEM_PD_BY_SW=1, logo quem liga o dominio e'
	 * `esp_wifi_bt_power_domain_on()`: limpa WIFI_FORCE_PD, espera
	 * 10 us, liga o clock comum, reseta o modem (MODEM_RESET_FIELD_
	 * WHEN_PU) e limpa WIFI_FORCE_ISO.  Sem isso a PHY nao acorda.
	 */
	RTC_BASE	= 0x60008000,
	RTC_DIG_PWC	= 0x90,
	RTC_DIG_ISO	= 0x94,
	WIFI_FORCE_PD	= 1 << 17,
	WIFI_FORCE_ISO	= 1 << 28,

	/*
	 * SYSTEM_WIFIBB_RST|FE_RST|WIFIMAC_RST|BTBB_RST|BTMAC_RST(BIT 4)|
	 * RW_BTMAC_RST|RW_BTMAC_REG_RST|BTBB_REG_RST =
	 * MODEM_RESET_FIELD_WHEN_PU (syscon_reg.h:219) = 0x2A1F.
	 * O valor antigo (0x2b0f) tinha o BIT 8 (que nao e' reset nenhum)
	 * no lugar do BIT 4 (BTMAC_RST): o pulso nao era o do IDF.
	 */
	MODEM_RESET	= 0x2a1f,
};

#define SYSCON(r)	(*(volatile uint*)(SYSCON_BASE + (r)))
#define RTCCNTL(r)	(*(volatile uint*)(RTC_BASE + (r)))

/* `esp_phy_calibration_data_t`: version[4] + mac[6] + opaque[1894] */
enum { CALDATASZ = 1904 };

extern uchar	phy_init_params[128];		/* wifi/phyinit.c (gerado) */
extern int	register_chipv7_phy(void*, void*, int);
extern void	phy_bbpll_en_usb(int);
extern void	phy_wifi_enable_set(uchar);	/* libphy/phy_reg.o (windowed) */
extern void	*g_phyFuns;			/* libphy/phy_init.o */
int		osi_read_mac(uchar*, uint);

static uchar	phycaldata[CALDATASZ] __attribute__((aligned(16)));

/*
 * Modem sleep turns the PHY off and on between beacons (osi_phy_disable
 * / osi_phy_enable).  Only the first enable may calibrate: after that,
 * IDF's esp_phy_enable runs phy_wakeup_init() and restores the digital
 * registers it saved on the way down (phy_digital_regs_store/load,
 * SOC_PHY_DIG_REGS_MEM_SIZE = 21 words on the S3), and esp_phy_disable
 * saves them, closes the RF and parks the temperature sensor.  Running
 * the whole first-time path again (MODEM_RESET, a fresh FULL
 * calibration) on every wake left the radio deaf: a beacon timeout
 * ~6 s after set_ps(MIN_MODEM), then no scan results until reboot
 * (round wifips-r1).
 */
extern void	phy_wakeup_init(void);		/* libphy/phy_api.o */
extern void	phy_close_rf(void);
extern void	phy_xpd_tsens(void);
extern void	phy_dig_reg_backup(int, ulong*);	/* libphy/phy_feature.o */
static int	phycal;			/* the first enable (calibration) ran */
static int	phyregsaved;
ulong	phywakes;		/* PHY wakes from modem sleep (ifstats) */
static ulong	phydigregs[21];

/*
 * PLL tracking.  IDF (esp_phy/src/phy_common.c, phy_track_pll) runs
 * phy_param_track_tot(wifi, ble) from a 1 s esp_timer while the PHY is
 * on, and right away on each enable when a second has passed.  Without
 * it the RF PLL drifts as the chip warms up: on the Sticky, beacon
 * timeouts started ~18 min after boot with power save off (one every
 * 14-37 s, 49 in total), and with modem sleep after ~4 min, with pings
 * at 150 ms that only a reboot fixed.  wifi_phy_track() is called from
 * the wifi timer kproc every tick and from osi_phy_enable.
 */
extern void	phy_param_track_tot(int, int);	/* libphy/phy_track.o */
extern int	wifi_phy;
static int	phyup;
static ulong	phytrackms;
ulong	phytracks;		/* tracking runs (ifstats) */

void
wifi_phy_track(void)
{
#if WIFI >= 3
	ulong a[6], now;

	if(!phyup || !phycal || wifi_phy != 1)
		return;
	now = TK2MS(MACHP(0)->ticks);
	if(phytracks != 0 && now - phytrackms < 1000)
		return;
	phytrackms = now;
	memset(a, 0, sizeof a);
	a[0] = 1;	/* wifi */
	a[1] = 0;	/* ble / 802.15.4 */
	wifi_callw((void*)phy_param_track_tot, a);
	phytracks++;
#endif
}
static int	phyup;

/* the PHY is calibrated once and shared with the BLE controller (ble/ble.c) */
int
wifi_phy_isup(void)
{
	return phyup;
}

/*
 * WIFIPHY=0 desliga a init da PHY (o QEMU nao emula os registradores
 * analogicos: a calibracao pode esperar para sempre por um bit que nunca
 * vem).  No silicio e' 1.
 */
#ifndef WIFIPHY
#define WIFIPHY 1
#endif
int		wifi_phy = WIFIPHY;

/* WIFIPHY=2: tabela de funcoes de PHY falsa (so' QEMU, ver fakephy.S) */
#if WIFI >= 3
extern void	wifi_wstub0(void);
static void	*wifi_fakefuns[256];
static int	wifi_fakeused;

void
wifi_fake_phy(void)
{
	int i;

	for(i = 0; i < nelem(wifi_fakefuns); i++)
		wifi_fakefuns[i] = (void*)wifi_wstub0;
	g_phyFuns = wifi_fakefuns;
	wifi_fakeused = 1;
	wifi_osi_log("phy: FAKE g_phyFuns (%d entries -> wifi_wstub0); "
		"QEMU only", nelem(wifi_fakefuns));
}

int
wifi_phy_ready(void)
{
	return g_phyFuns != nil;
}
#else
/*
 * WIFI=1/2 (Phase A shim, the hardware build): no PHY and no libphy
 * reference.  wifibringup() still names these, but never runs, so the
 * stubs keep the link small and the DRAM budget unchanged.
 */
void
wifi_fake_phy(void)
{
}

int
wifi_phy_ready(void)
{
	return 0;
}
#endif

void
osi_phy_enable(void)
{
	ulong a[6];
	int r;

	/*
	 * WIFI=1/2 is the Phase A shim (and the hardware build): keep the
	 * slot as a no-op so the linker does not pull libphy/phyinit for an
	 * image that never starts the radio.  Only WIFI=3 reaches the real
	 * PHY path.
	 */
#if WIFI < 3
	USED(a);
	USED(r);
	warnonce(53, "phy_enable: WIFI<3 (shim only; no PHY)");
#else
	if(phyup)
		return;
	if(!wifi_phy){
		warnonce(53, "phy_enable: WIFIPHY=0 (no PHY; QEMU only)");
		return;
	}
	if(wifi_phy == 2){
		wifi_fake_phy();
		phyup = 1;
		return;
	}
	if(phycal){
		/* a wake from modem sleep: no reset, no calibration */
		SYSCON(WIFI_CLK_EN) |= CLK_PHY;
		memset(a, 0, sizeof a);
		wifi_callw((void*)phy_wakeup_init, a);
		if(phyregsaved){
			memset(a, 0, sizeof a);
			a[0] = 0;
			a[1] = (ulong)phydigregs;
			wifi_callw((void*)phy_dig_reg_backup, a);
		}
		/* no phy_bbpll_en_usb here: IDF calls it only on the first
		 * (calibrating) enable, and it touches the BBPLL */
		memset(a, 0, sizeof a);
		a[0] = 1;
		wifi_callw((void*)phy_wifi_enable_set, a);
		phywakes++;
		phyup = 1;
		wifi_phy_track();
		return;
	}
	/* 1) dominio de energia do WiFi (esp_wifi_bt_power_domain_on) */
	RTCCNTL(RTC_DIG_PWC) &= ~WIFI_FORCE_PD;
	microdelay(10);
	SYSCON(WIFI_CLK_EN) |= CLK_BT_COMMON;
	SYSCON(WIFI_RST_EN) |= MODEM_RESET;
	SYSCON(WIFI_RST_EN) &= ~MODEM_RESET;
	RTCCNTL(RTC_DIG_ISO) &= ~WIFI_FORCE_ISO;
	/* 2) clock da calibracao da PHY (phy_module_enable) */
	SYSCON(WIFI_CLK_EN) |= CLK_PHY;
	memset(phycaldata, 0, sizeof phycaldata);
	osi_read_mac(phycaldata + 4, 0);	/* cal_data->mac (STA) */
	/*
	 * Keep the USB PHY on.  Our console is the USB-Serial-JTAG, and on
	 * the S3 the PHY library turns the USB PHY off to help the radio
	 * unless told otherwise.  IDF calls phy_bbpll_en_usb(true) right
	 * here when CONFIG_ESP_PHY_ENABLE_USB is set, which is the default
	 * on the S3 (esp_phy/src/phy_init.c, esp_phy/Kconfig).  Without it
	 * the console went silent a few ms into the scan (rounds 2 and 3).
	 */
	memset(a, 0, sizeof a);
	a[0] = 1;
	wifi_callw((void*)phy_bbpll_en_usb, a);
	wifi_osi_log("phy: phy_bbpll_en_usb(1)");
	memset(a, 0, sizeof a);
	a[0] = (ulong)phy_init_params;
	a[1] = (ulong)phycaldata;
	a[2] = 2;				/* PHY_RF_CAL_FULL */
	wifi_osi_log("phy: register_chipv7_phy(init_data, cal, FULL) ...");
	r = (int)wifi_callw((void*)register_chipv7_phy, a);
	wifi_osi_log("phy: register_chipv7_phy -> %d (g_phyFuns %s)",
		r, g_phyFuns == nil ? "NIL" : "ok");
	/*
	 * 3) phy_wifi_enable_set(1), como o adapter do IDF/NuttX faz DEPOIS
	 * do esp_phy_enable (`esp32s3_wifi_adapter.c:1953`: esp_phy_enable()
	 * seguido de phy_wifi_enable_set(1)).  No S3 essa funcao liga o
	 * BIT(1) do SYSCON_WIFI_BB_CFG (0x6002600c) -- a porta do baseband
	 * do WiFi; sem ela o MAC/WDEV nao responde (o `hal_init` gira no
	 * handshake 0x60033d14).  O simbolo esta' em libphy/phy_reg.o, que
	 * ja' esta' no pull; a referencia daqui tambem impede o
	 * --gc-sections de descartar a funcao (era o caso antes: o
	 * phy_init.o referenciava, mas nada de fora puxava a secao).
	 * ABI windowed: chama pelo trampolim, como o register_chipv7_phy.
	 */
	memset(a, 0, sizeof a);
	a[0] = 1;
	wifi_callw((void*)phy_wifi_enable_set, a);
	wifi_osi_log("phy: phy_wifi_enable_set(1)");
	phycal = 1;
	{
		extern int wifi_mac_handshake(char*);
		wifi_mac_handshake("after-phy");
	}
	phyup = 1;
#endif
}

void
osi_phy_disable(void)
{
	if(!phyup)
		return;
	phyup = 0;
#if WIFI >= 3
	if(wifi_phy == 1){
		ulong a[6];

		memset(a, 0, sizeof a);
		a[0] = 0;
		wifi_callw((void*)phy_wifi_enable_set, a);
		/* IDF esp_phy_disable: save the digital registers, RF off */
		memset(a, 0, sizeof a);
		a[0] = 1;
		a[1] = (ulong)phydigregs;
		wifi_callw((void*)phy_dig_reg_backup, a);
		phyregsaved = 1;
		memset(a, 0, sizeof a);
		wifi_callw((void*)phy_close_rf, a);
		memset(a, 0, sizeof a);
		wifi_callw((void*)phy_xpd_tsens, a);
		if(phywakes == 0)
			wifi_osi_log("phy: phy_wifi_enable_set(0), regs saved, rf closed");
	}
#endif
	SYSCON(WIFI_CLK_EN) &= ~CLK_PHY;
}

int
osi_phy_update_country_info(char *country)
{
	USED(country);
	warnonce(54, "phy_update_country_info: no regulatory table (Phase C)");
	return ESP_OK;
}

void
osi_wifi_reset_mac(void)
{
	/*
	 * IDF: periph_module_reset(PERIPH_WIFI_MODULE), which on the S3 is
	 * SYSTEM_WIFIMAC_RST (BIT 2) alone (hal/esp32s3 clk_gate_ll.h).  The
	 * blob calls this slot right AFTER _phy_enable, so pulsing WIFIBB
	 * and FE too (as we used to) wiped the PHY calibration: round 15
	 * showed the FE gain tables (0x60006014.., 0x60006184..) set by
	 * the oracle and all zero here, and the radio heard nothing.
	 */
	SYSCON(WIFI_RST_EN) |= WIFIMAC_RST;
	SYSCON(WIFI_RST_EN) &= ~WIFIMAC_RST;
}

void
osi_wifi_clock_enable(void)
{
	/* `wifi_module_enable()` no S3: o bit WIFI_EN e' 0 (o clock vem do
	 * common, ligado no _phy_enable) e o RST_EN ja' esta' limpo. */
	SYSCON(WIFI_CLK_EN) |= CLK_BT_COMMON;
}

void
osi_wifi_clock_disable(void)
{
	/* nao desliga o common: a PHY continua de pe' (como no IDF, que so'
	 * derruba o common no esp_phy_disable). */
}

/*
 * MAC de fabrica do S3: efuse BLK1 (RD_MAC_SPI_SYS_0/1), como
 * esp_efuse_mac_get_default().  Tipo: 0=STA (base), 1=AP (base+1),
 * 2=BT (base+2), como esp_read_mac().
 */
enum {
	EFUSE_BASE	= 0x60007000,
	EFUSE_MAC0	= 0x44,
	EFUSE_MAC1	= 0x48,
};

int
osi_read_mac(uchar *mac, uint type)
{
	uint lo, hi;

	if(mac == nil)
		return ESP_ERR_INVALID_ARG;
	lo = *(volatile uint*)(EFUSE_BASE + EFUSE_MAC0);
	hi = *(volatile uint*)(EFUSE_BASE + EFUSE_MAC1);
	/* the efuse keeps the MAC byte-reversed; IDF's
	 * esp_efuse_mac_get_default() turns it around.  Round 13's register
	 * diff (0x60033000/04 against the IDF oracle) showed ours reversed. */
	mac[0] = hi >> 8;
	mac[1] = hi;
	mac[2] = lo >> 24;
	mac[3] = lo >> 16;
	mac[4] = lo >> 8;
	mac[5] = lo;
	if(lo == 0 && (hi & 0xffff) == 0){
		/* efuse ilegivel/vazia: MAC localmente administrada */
		mac[0] = 0x02; mac[1] = 0x00; mac[2] = 0x00;
		mac[3] = 0x00; mac[4] = 0x00; mac[5] = 0x01;
		wifi_osi_log("read_mac: efuse empty, using a local MAC");
	}
	if(type == 1)
		mac[5] += 1;
	else if(type == 2)
		mac[5] += 2;
	return ESP_OK;
}

/* ---- misc ---------------------------------------------------------- */
int
osi_env_is_chip(void)
{
	return 1;
}

void
osi_noop(void)
{
}

/*
 * Slots ainda nao implementados.  O primeiro uso de cada um vira uma
 * linha de log (com o nome do slot) -- assim um caminho novo do blob se
 * identifica sozinho.
 */
void*
osi_stub_null(void)
{
	int slot = wifi_osi_lastslot;

	if(slot >= 0 && slot < WIFI_OSI_NSLOTS){
		uint bit = 1U << (slot & 31);
		int w = slot >> 5;

		if((osi_stubseen[w] & bit) == 0){
			osi_stubseen[w] |= bit;
			wifi_osi_log("slot %d %s: stub (returns 0)", slot,
				wifi_osi_name[slot]);
		}
	}
	return nil;
}

void*
osi_stub_zero(void)
{
	return nil;
}

uint
osi_coex_flexible_period_get(void)
{
	return 1;		/* o valor que o IDF devolve sem coex */
}

/* ---- log do blob --------------------------------------------------- */
/*
 * net80211_printf/pp_printf/phy_printf e _log_write caem aqui.  O blob
 * chama com a ABI windowed e o texto vem do rodata dele; formatamos com
 * o vseprint do Inferno (verbos %d %x %s %p %u %c e largura/precisao).
 * Verbos que o vseprint nao conhece saem literais -- aceitavel para log.
 */
static void
vlog(char *fmt, va_list ap)
{
	char buf[300];

	if(fmt == nil)
		return;
	vseprint(buf, buf + sizeof buf - 2, fmt, ap);
	if(inisr()){
		intrputs("[wifi] ");
		intrputs(buf);
	}else
		print("[wifi] %s", buf);
}

void
osi_log_writev(uint level, char *tag, char *fmt, va_list ap)
{
	char buf[300];
	char *p;
	int n;

	USED(level);
	if(fmt == nil)
		return;
	/* o tag do IDF vem antes da mensagem, no MESMO prefixo do vlog */
	n = 0;
	if(tag != nil && tag[0] != 0){
		p = buf;
		while(*tag != 0 && p < buf + sizeof buf - 8)
			*p++ = *tag++;
		*p++ = ':';
		*p++ = ' ';
		n = p - buf;
	}
	if(n == 0){
		n = sizeof buf - 2;
		n = 0;
	}
	if(n + 2 >= sizeof buf)
		n = 0;
	vseprint(buf + n, buf + sizeof buf - 2, fmt, ap);
	if(inisr()){
		intrputs("[wifi] ");
		intrputs(buf);
	}else
		print("[wifi] %s", buf);
}

void
osi_log_write(uint level, char *tag, char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	(void)level;
	(void)tag;
	vlog(fmt, ap);
	va_end(ap);
}

/* ---- registro ------------------------------------------------------ */
/*
 * `wifi_osi_funcs_register` e' do BLOB (ieee80211_api.o): ele confere a
 * versao em [0] e o magic em [0x1dc], guarda o ponteiro em g_osi_funcs_p
 * (dado da ROM, 0x3fcef940) e devolve 0 ou 0x102.  O nosso wrapper valida
 * o NOSSO struct antes (para o log ser claro) e chama o do blob pelo
 * caminho windowed.
 */
extern int wifi_osi_funcs_register(wifi_osi_funcs_t*);

int
wifi_osi_check(wifi_osi_funcs_t *f)
{
	if(f == nil)
		return ESP_ERR_INVALID_ARG;
	if(f->_version != WIFI_OSI_VERSION){
		wifi_osi_log("vtable: version %d, expected %d", f->_version,
			WIFI_OSI_VERSION);
		return ESP_ERR_INVALID_ARG;
	}
	if(f->_magic != WIFI_OSI_MAGIC){
		wifi_osi_log("vtable: magic 0x%ux at +0x1dc, expected 0x%ux",
			(uint)f->_magic, (uint)WIFI_OSI_MAGIC);
		return ESP_ERR_INVALID_ARG;
	}
	return ESP_OK;
}

int
wifi_shim_register(wifi_osi_funcs_t *f)
{
	ulong a[6];
	int r;

	r = wifi_osi_check(f);
	if(r != ESP_OK){
		wifi_osi_log("registration rejected by the shim (0x%ux)", (uint)r);
		return r;
	}
	memset(a, 0, sizeof a);
	a[0] = (ulong)f;
	r = (int)wifi_callw((void*)wifi_osi_funcs_register, a);
	if(r != ESP_OK)
		wifi_osi_log("the blob rejected the vtable (0x%ux)", (uint)r);
	return r;
}

/* quantos slots tem implementacao de verdade (para o relatorio) */
int
wifi_osi_implcount(void)
{
	extern char *wifi_osi_implname[];	/* gerado: nome ou nil */
	int i, n;

	n = 0;
	for(i = 1; i < WIFI_OSI_NSLOTS - 1; i++)
		if(wifi_osi_implname[i] != nil)
			n++;
	return n;
}

void
wifi_osi_init(void)
{
	if(osi_initdone)
		return;
	osi_initdone = 1;
	wifi_osi_lastslot = -1;
}
