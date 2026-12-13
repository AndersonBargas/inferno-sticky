/*
 * Perfis de energia do Sticky (round 83).
 *
 * O pedido da ficha 09 "energia" e' um seletor de perfil, e o perfil tem
 * que ter EFEITO, nao so' um rotulo.  Este port nao tem light sleep (nao
 * foi implementado, de proposito: ver docs/port-plan.md §83), entao o que
 * sobra para o perfil mudar de verdade e':
 *
 *   cpu     frequencia da CPU: 80 ou 160 MHz (clock.c, cpuset).  E' o
 *           knob mais grosso: o interpretador Limbo, os lacos de espera
 *           do epd e todo o caminho de desenho escalam com ele.  Medido
 *           no silicio (round 63): no epd, o envio dos planos cai de
 *           221 ms para 69 ms por plano (3x, nao 2x -- o laco de espera
 *           do SPI e' CPU-bound).
 *   beat    periodo da linha `beat: ...' do console (beat.c, beatset).
 *           5 s -> 2 s e' mais log (e mais UART), 10 s e' menos.
 *   wake    intervalo do wake de ocioso do GT911 (touch.c,
 *           touchwakeset): de quanto em quanto tempo o kproc do touch
 *           pulsa o INT para saber se o chip esta' vivo.  Curto = o
 *           primeiro toque depois de uma pausa aparece antes; longo =
 *           menos corrente no touch.
 *   quiet   janela de silencio do epd (epd.c, epdsetquiet): quanto tempo
 *           o painel espera o desenho parar antes de mandar a imagem.
 *           Longa = menos refreshes (menos energia, mais atraso); curta =
 *           mais refreshes (interface mais "viva", mais energia).
 *
 * A politica de refresh da Mesa (um refresh por janela, conteudo mais
 * novo) NAO esta' aqui: ela e' do cliente (mesa.b) e o perfil so' ajusta
 * a janela do relogio/ambiente.  Ver docs/port-plan.md §83.
 *
 * O estado e' um inteiro (ProfEco/ProfBal/ProfPerf) sem persistencia: um
 * reboot volta para o default (equilibrado).  Gravar em /data exigiria a
 * escrita da particao `data', que segue sem confirmacao no silicio
 * (§81.10) -- e um perfil que mente sobreviver e nao sobrevive e' pior
 * que um perfil honestamente volatil.
 *
 * /dev/power (devsensors.c) le' profstr() e escreve profset(); a ficha 09
 * usa os dois.  `echo desempenho > /dev/power` no shell faz o mesmo.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

int	powprofile = ProfBal;

static char *profnames[Nprof] = {
	"econômico",
	"equilibrado",
	"desempenho",
};

/* (cpu MHz, beat ms, wake ms, quiet ms) */
static struct {
	int	mhz;
	int	beatms;
	int	wakems;
	int	quietms;
} proftab[Nprof] = {
	[ProfEco]	= {  80, 10000, 10000, 250 },
	[ProfBal]	= { 160,  5000,  5000, 150 },
	[ProfPerf]	= { 160,  2000,  1000, 100 },
};

char*
profnth(int n)
{
	if(n < 0 || n >= Nprof)
		return "?";
	return profnames[n];
}

int
profidx(char *s)
{
	int i;

	for(i = 0; i < Nprof; i++)
		if(strcmp(s, profnames[i]) == 0)
			return i;
	/* apelidos curtos: sao o que os botoes da ficha 09 mostram */
	if(strcmp(s, "eco") == 0 || strcmp(s, "economico") == 0)
		return ProfEco;
	if(strcmp(s, "bal") == 0 || strcmp(s, "equilibrado") == 0 ||
	   strcmp(s, "balanced") == 0)
		return ProfBal;
	if(strcmp(s, "perf") == 0 || strcmp(s, "desempenho") == 0)
		return ProfPerf;
	return -1;
}

/*
 * Aplica o perfil n.  Idempotente: chamar de novo com o mesmo n reaplica
 * os quatro knobs (barato: cpuset sai na hora se a frequencia ja' e' a
 * pedida).  Devolve 0.
 */
static int
profapply(int n)
{
	if(n < 0 || n >= Nprof)
		return -1;
	powprofile = n;
	/* CPU primeiro: e' o que muda o custo de todo o resto */
	cpuset(proftab[n].mhz);
	beatset(proftab[n].beatms);
	touchwakeset(proftab[n].wakems);
	epdsetquiet(proftab[n].quietms);
	return 0;
}

int
profset(char *name)
{
	int n;

	n = profidx(name);
	if(n < 0)
		return -1;
	return profapply(n);
}

/*
 * Default do boot.  "equilibrado" = 160 MHz: o silicio desta unidade ja'
 * rodou 160 MHz (round 63, `CPUMHZ=160`) e o ganho e' grande no toque
 * (compose e planos do epd).  O knob `PROFILE=eco` da Makefile permite
 * gravar uma imagem de 80 MHz sem tocar no codigo -- util se um dia
 * aparecer uma unidade que nao suba a PLL.
 */
int
profinit(void)
{
#ifndef PROFILE
#define	PROFILE	"equilibrado"
#endif
	int n;

	n = profidx(PROFILE);
	if(n < 0)
		n = ProfBal;
	profapply(n);
	return 0;
}

/*
 * Texto do /dev/power.  Uma linha chave=valor, sem virgula, para o shell
 * e a Mesa lerem com o mesmo parser simples do /dev/battery:
 *
 *   profile=equilibrado cpu=160 beat=5000 wake=5000 quiet=150 uptime=123456ms
 *
 * `uptime` vem do relogio do kernel (clockuptimems), nao do RTC: e' o
 * tempo desde o clockinit, que e' o que interessa para "ha quanto tempo
 * esta' ligado".
 */
char*
profstr(char *buf, int n)
{
	snprint(buf, n, "profile=%s cpu=%d beat=%d wake=%d quiet=%d uptime=%ludms\n",
		profnames[powprofile], clockmhz, proftab[powprofile].beatms,
		proftab[powprofile].wakems, proftab[powprofile].quietms,
		clockuptimems());
	return buf;
}
