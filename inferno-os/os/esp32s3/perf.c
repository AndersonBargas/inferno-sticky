/*
 * perf.c -- marcas de tempo do boot e perfil do caminho de desenho.
 *
 * Sessao de PERFORMANCE (latencia).  Duas perguntas:
 *
 *   1. do RST ate' o primeiro pixel no painel: onde estao os segundos?
 *   2. da leitura do toque ate' a ficha nova: quanto e' decisao, desenho,
 *      espera do epd e refresh?
 *
 * O relogio e' o SYSTIMER do SoC (UNIT0, 16 MHz), o mesmo do epd.c/beat.c,
 * mas lido AQUI sem depender do epdinit: as primeiras marcas sao antes de
 * qualquer driver de console, e o contador do SYSTIMER comeca a contar no
 * reset do chip -- entao a marca do main() ja' inclui ROM + bootloader.
 * Esse numero e' o "reset -> app" que ninguem mede.
 *
 * O dump e' UMA linha (o console a 115200 custa ~87 us por byte: uma linha
 * de 120 bytes e' 10 ms, e nao vale gastar mais que isso no caminho
 * critico).  Ele sai no fim do primeiro refresh (o "primeiro pixel") ou,
 * se o painel nao responder, na 5a volta do beat (25 s).
 *
 * Sem SYSTIMER (QEMU nao emula o contador direito) os numeros saem em 0 e
 * nada mais muda: perfnowus() devolve 0 e as marcas ficam todas em 0, o
 * que o dump mostra como "(sem relogio)".
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	SYSTIMER	= 0x60023000,
	STCONF		= 0x00,		/* CLK_EN bit31, UNIT0_WORK_EN bit30 */
	STUNIT0_OP	= 0x04,		/* UPDATE bit30 (W), VALUE_VALID bit29 */
	STUNIT0_VALUE_LO = 0x44,
	STTICKUS	= 16,		/* 16 ticks por microssegundo */
	STCLKEN		= 1UL<<31,
	STWORKEN	= 1UL<<30,
	STUPDATE	= 1UL<<30,
	STVALID		= 1UL<<29,

	NMARK		= 24,
	NDRAW		= 2,		/* 0 = retangulo ('d'), 1 = string ('s'/'x') */
};

typedef struct Mark Mark;
struct Mark {
	char	*name;
	ulong	us;
};

/* contadores do GC do Dis (gc.c): o custo de Limbo deste port estava
 * aqui -- rungc() a cada passo da VM em vez de 1 a cada 256 (ver dis.c) */
extern ulong gcnruns, gcsweeps, gcepochs;

static Mark	marks[NMARK];
static int	nmarks;
static int	perfok;		/* o SYSTIMER conta */
static int	perfdead;	/* ja' desistimos de esperar o VALID */
static int	dumped;
static char	*zeroname = "?";

/*
 * Contadores do caminho de desenho (devdraw.c): quantas chamadas, quanto
 * custou o memdraw e quanto custou o dstflush (= flushmemscreen ->
 * epdmarkdirty), que e' onde um refresh pode ser disparado no meio de
 * uma rajada de desenho.
 */
static struct {
	ulong	n;		/* chamadas */
	ulong	memus;		/* tempo dentro do memdraw */
	ulong	flushus;	/* tempo dentro do dstflush */
	ulong	npx;		/* pixels (area do retangulo) */
	ulong	nch;		/* runes (so' texto) */
} drawprof[NDRAW];

/*
 * Le o contador do UNIT0.  O hardware so' atualiza VALUE_LO/HI quando o
 * UPDATE e' disparado; sem o snapshot os registradores podem ficar
 * congelados (foi o que aconteceu na prof1 do round 63).
 */
static int
stsamp(void)
{
	volatile ulong *op;
	int i;

	op = (volatile ulong*)(SYSTIMER+STUNIT0_OP);
	*op = STUPDATE;
	for(i = 0; i < 200; i++)
		if((*op & STVALID) != 0)
			return 0;
	return -1;
}

ulong
perfnowus(void)
{
	static ulong last;

	if(perfdead)
		return last;
	if(!perfok){
		/*
		 * Liga o relogio na primeira chamada (idempotente e sem
		 * efeito colateral: o epdinit faz o mesmo depois).  Assim a
		 * marca do main() ja' vale.
		 */
		*(volatile ulong*)(SYSTIMER+STCONF) |= STCLKEN|STWORKEN;
		perfok = 1;
	}
	if(stsamp() == 0)
		last = *(volatile ulong*)(SYSTIMER+STUNIT0_VALUE_LO)/STTICKUS;
	return last;
}

void
perfmark(char *name)
{
	if(nmarks < NMARK){
		marks[nmarks].name = name;
		marks[nmarks].us = perfnowus();
		nmarks++;
	}
}

/*
 * Retrato do caminho de desenho (devdraw.c chama a cada 'd' e cada 's').
 */
void
perfdraw(int kind, ulong memus, ulong flushus, long npx, int nch)
{
	if(kind < 0 || kind >= NDRAW)
		return;
	drawprof[kind].n++;
	drawprof[kind].memus += memus;
	drawprof[kind].flushus += flushus;
	if(npx > 0)
		drawprof[kind].npx += npx;
	if(nch > 0)
		drawprof[kind].nch += nch;
}

/*
 * Uma linha so'.  O `us' absoluto e' desde o reset do chip; o `+ms' e' o
 * delta para a marca anterior -- e' o que responde "onde estao os
 * segundos" sem precisar de aritmetica na leitura do log.
 */
void
perfdump(void)
{
	ulong base, prev;
	int i;

	if(dumped)
		return;
	dumped = 1;
	base = prev = 0;
	if(nmarks == 0)
		return;
	/*
	 * O print do kernel tem teto de PRINTSIZE (256 B) por chamada -- uma
	 * linha unica com as 15 marcas era cortada no meio ("late0="), e
	 * antes disso as marcas saiam em prints separados e o `lateinit'
	 * (touch/sensores) intercalava linhas no meio dos numeros (visto no
	 * QEMU e no silicio no `ref1').  Solucao: 3 linhas de <= 5 marcas,
	 * cada uma atomica (o uartputs tem lock).
	 */
	{
		static char b[256];
		int i, k, n;

		for(k = 0, i = 0; i < nmarks; k++){
			n = 0;
			b[0] = 0;
			if(k == 0)
				n = snprint(b, sizeof b - 1, "perf: boot(us desde o RST)");
			else
				n = snprint(b, sizeof b - 1, "perf: boot/%d", k + 1);
			for(; i < nmarks && i < (k + 1) * 5; i++){
				if(i == 0)
					base = prev = marks[i].us;
				n += snprint(b + n, sizeof b - 1 - n, " %s=%lud(+%lud)",
					marks[i].name ? marks[i].name : zeroname,
					marks[i].us, i == 0 ? 0UL : marks[i].us - prev);
				prev = marks[i].us;
			}
			if(i >= nmarks)
				snprint(b + n, sizeof b - 1 - n, " | reset->app=%ludms\n",
					base/1000);
			else
				snprint(b + n, sizeof b - 1 - n, "\n");
			print("%s", b);
		}
	}
	print("perf: desenho ret=%lud(%ludus mem %ludus flush %ludpx) txt=%lud(%ludus mem %ludus flush %ludrunes) flush=%lud ref=%lud\n",
		drawprof[0].n, drawprof[0].memus, drawprof[0].flushus, drawprof[0].npx,
		drawprof[1].n, drawprof[1].memus, drawprof[1].flushus, drawprof[1].nch,
		epdflushcalls, epdrefstart);
	print("perf: gc fatias=%lud varreduras=%lud epocas=%lud\n",
		gcnruns, gcsweeps, gcepochs);
}
