/*
 * Fase C (round 79): perfil de PC do bring-up do WiFi.
 *
 * O `start` do blob para dentro do `g_phyFuns` (pll_cal / set_chanfreq),
 * que nao passa pela vtable -- o traco de slots nao ve.  Aqui o tick de
 * 100 Hz amostra o PC interrompido (`ur->pc`) num anel; quando o bring-up
 * nao termina em 5 s (watchdog), o proprio ISR despeja um histograma de
 * 4 KB, as ultimas amostras e a sonda de registradores da fase P0 (§91:
 * DIG_PWC, DIG_ISO, RST_EN, c00, d04, WDEV_RND, d14, CLK_EN).  Tudo com
 * `intrputs` (sem lock, seguro no ISR).
 *
 * Liga so' no build com WIFIPROF=1; nos outros `wifi_prof_on` fica 0 e o
 * custo no tick e' um teste.  O aviso "sem despejo" do stop e' sinal de
 * que o bring-up voltou (ou seja, passou do ponto que travava).
 */
#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"../port/error.h"
#include	"ureg.h"

#define NPROF	512		/* 5,12 s de historico a 100 Hz */
#define WDPROF	500		/* 5 s sem terminar -> despeja (anel = 5,12 s) */
#define PROFBASE	0x42000000UL
#define PROFSZ		0x00100000UL	/* 1 MB de IROM */
#define PROFBUCK	4096
#define PROFN		(PROFSZ/PROFBUCK)

/* wifi/wifi.c: sonda de registradores da fase P0 (§91); usa intrputs,
 * entao serve tanto no boot quanto aqui no ISR do despejo. */
extern void	wifi_probe_dump(char *tag);
extern void	wifi_regdump(char *tag);

#ifndef WIFIPROF
/*
 * Build normal: so' os simbolos que o clock.c referencia.  O perfil
 * inteiro (anel, despejo, sondas) fica no build com WIFIPROF=1.
 */
int	wifi_prof_on;

void
wifi_prof_tick(Ureg *ur)
{
	USED(ur);
}

void
wifi_prof_start(void)
{
}

void
wifi_prof_stop(void)
{
}

#else

int	wifi_prof_on;
static ulong	profbuf[NPROF];
static int	profn;
static ulong	profstart;
static int	profdumped;

static ulong
getwb(void)
{
	ulong wb;

	asm volatile("rsr %0, windowbase" : "=r"(wb));
	return wb;
}

void
wifi_prof_start(void)
{
	profn = 0;
	profdumped = 0;
	profstart = MACHP(0)->ticks;
	faultprofbuf = profbuf;		/* fault record (intr.c) */
	faultprofn = &profn;
	faultprofsz = NPROF;
	wifi_prof_on = 1;
	intrputs("[wifi] prof: ligado (100 Hz, anel 512)\n");
}

void
wifi_prof_stop(void)
{
	wifi_prof_on = 0;
	if(!profdumped)
		intrputs("[wifi] prof: bring-up terminou, sem despejo\n");
}

static void
prof_macwin(char *tag, ulong base, int n)
{
	char buf[128];
	int i, k, m;
	ulong v[4];

	for(i = 0; i < n; i += 4){
		m = n - i;
		if(m > 4)
			m = 4;
		for(k = 0; k < m; k++)
			v[k] = *(volatile ulong*)(base + 4*(i + k));
		switch(m){
		case 4:
			snprint(buf, sizeof buf,
				"[wifi] prof: %s %p: %p %p %p %p\n", tag,
				(void*)(base + 4*i), (void*)v[0], (void*)v[1],
				(void*)v[2], (void*)v[3]);
			break;
		case 3:
			snprint(buf, sizeof buf,
				"[wifi] prof: %s %p: %p %p %p\n", tag,
				(void*)(base + 4*i), (void*)v[0], (void*)v[1],
				(void*)v[2]);
			break;
		case 2:
			snprint(buf, sizeof buf,
				"[wifi] prof: %s %p: %p %p\n", tag,
				(void*)(base + 4*i), (void*)v[0], (void*)v[1]);
			break;
		default:
			snprint(buf, sizeof buf,
				"[wifi] prof: %s %p: %p\n", tag,
				(void*)(base + 4*i), (void*)v[0]);
			break;
		}
		intrputs(buf);
	}
}

static void
prof_dump(Ureg *ur)
{
	ulong hist[PROFN], pc, b;
	int i, n, k, best, bestn, nz;
	char buf[110];

	memset(hist, 0, sizeof hist);
	n = profn < NPROF ? profn : NPROF;
	nz = 0;
	for(i = 0; i < n; i++){
		pc = profbuf[i];
		if(pc >= PROFBASE && pc < PROFBASE + PROFSZ)
			hist[(pc - PROFBASE) / PROFBUCK]++;
		else
			nz++;
	}
	k = 0;
	for(i = 0; i < n && k < n; i++)
		if(profbuf[i] >= PROFBASE && profbuf[i] < PROFBASE + PROFSZ)
			k++;
	snprint(buf, sizeof buf,
		"[wifi] prof: %d amostras, pc=%p wb=%lud, fora=0x%x\n",
		n, (void*)ur->pc, getwb(), nz);
	intrputs(buf);

	/* top 10 buckets (4 KB cada) */
	for(k = 0; k < 10; k++){
		best = -1;
		bestn = 0;
		for(i = 0; i < PROFN; i++)
			if(hist[i] > bestn){
				bestn = hist[i];
				best = i;
			}
		if(best < 0 || bestn == 0)
			break;
		b = PROFBASE + (ulong)best * PROFBUCK;
		snprint(buf, sizeof buf, "[wifi] prof:   %p  %d\n",
			(void*)b, bestn);
		intrputs(buf);
		hist[best] = 0;
	}

	/* o que o hardware diz: 0x60033d14 e' o handshake em que o
	 * hal_init gira no QEMU (bit1=pedido, bit0=pronto) e a sonda do
	 * wifi.c (fase P0, §91) le' tambem DIG_PWC/DIG_ISO/RST_EN/c00/d04
	 * e o WDEV_RND (0x6003507c).  Esta e' a leitura "depois" da janela
	 * de 5 s; a "antes" e' a `pos-powerup`/`pre-start` do boot. */
	wifi_probe_dump(profdumped <= 1 ? "depois5s" : "depois10s");
	if(profdumped <= 1)
		wifi_regdump("depois5s");

	/* teste do handshake: o registrador aceita escrita? o bit 0 aparece
	 * depois de um tempo?  (le, forca bit 1, le de novo, espera 1 ms,
	 * le; no fim devolve o valor lido) */
	{
		ulong v0, v1, v2;

		v0 = *(volatile ulong*)0x60033d14;
		*(volatile ulong*)0x60033d14 = v0 | 2;
		v1 = *(volatile ulong*)0x60033d14;
		microdelay(1000);
		v2 = *(volatile ulong*)0x60033d14;
		snprint(buf, sizeof buf, "[wifi] prof: d14 le=%p pos-wr=%p "
			"1ms=%p\n", (void*)v0, (void*)v1, (void*)v2);
		intrputs(buf);
		*(volatile ulong*)0x60033d14 = v0;
	}
	/* interrupt state: a MAC interrupt that never drains would freeze
	 * everything without a fault (the level-1 dispatcher gives up after
	 * 64 rounds and is entered again at once) */
	{
		extern void (*wifi_osi_isr[32])(void*);
		int l;

		snprint(buf, sizeof buf, "[wifi] prof: int en=%p pend=%p "
			"stuck=%lud spurious=%lud ps=%p up=%p\n",
			(void*)intrgetenable(), (void*)intrgetpending(),
			intrstuck, intrspurious, (void*)ur->ps, (void*)up);
		intrputs(buf);
		for(l = 0; l < 32; l++)
			if(wifi_osi_isr[l] != nil){
				snprint(buf, sizeof buf, "[wifi] prof: "
					"int line %d isr=%p count=%lud\n", l,
					(void*)wifi_osi_isr[l], intrcount(l));
				intrputs(buf);
			}
	}
	{
		extern void wifi_wsave_dump_isr(void);
		extern void *wifi_lastq;
		extern int wifi_osi_lastslot;
		wifi_wsave_dump_isr();
		{
			extern void procdumpisr(void (*)(char*));
			procdumpisr(intrputs);
		}
		snprint(buf, sizeof buf, "[wifi] prof: lastq %p lastslot %d\n",
			wifi_lastq, wifi_osi_lastslot);
		intrputs(buf);
	}
	/* janelas do bloco do MAC em volta do handshake */
	prof_macwin("c00", 0x60033c00, 8);
	prof_macwin("d00", 0x60033d00, 8);
	prof_macwin("d8 ", 0x60033d08, 8);
	prof_macwin("d1c", 0x60033d1c, 8);
	prof_macwin("c2c", 0x60033c2c, 8);
	prof_macwin("000", 0x60033000, 8);
	prof_macwin("400", 0x60033400, 8);

	/* ultimas 10 amostras cruas */
	for(n = 10; n > 0; n--){
		i = (profn - n + NPROF * 2) % NPROF;
		snprint(buf, sizeof buf, "[wifi] prof:   ult %p\n",
			(void*)profbuf[i]);
		intrputs(buf);
	}
}

void
wifi_prof_tick(Ureg *ur)
{
	if(!wifi_prof_on)
		return;
	profbuf[profn % NPROF] = ur->pc;
	profn++;
	/* dois despejos: 5 s e 10 s (o anel cobre 5,12 s) */
	if(profdumped < 2 && MACHP(0)->ticks - profstart >= WDPROF*(profdumped+1)){
		profdumped++;
		prof_dump(ur);
	}
}

#endif	/* WIFIPROF */
