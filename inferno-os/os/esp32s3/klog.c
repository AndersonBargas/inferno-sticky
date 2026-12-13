/*
 * Anel do console do kernel -- a fonte do /dev/log (ver devsensors.c).
 *
 * O `print' do kernel termina em putstrn0() -> screenputs() -> uartputs()
 * (os/esp32s3/uart.c).  O uartputs entrega cada mensagem aqui, entao o que
 * o UART mostra e' o que o anel guarda -- com UMA excecao, o filtro:
 *
 *   - "epd: r#..." (3 linhas por refresh, epd.c) e "flush#..." (screen.c)
 *     saem do anel.  Nao e' cosmetico: a janela do Log e' um cliente Tk,
 *     cada linha nova vira um desenho, cada desenho vira um refresh do
 *     painel, e cada refresh imprime as 3 linhas do epd -- realimentacao
 *     infinita, um refresh de 1,42 s atras do outro.  O UART continua
 *     vendo essas linhas (o filtro so' vale para o anel).
 *
 * O resto entra inteiro, linha a linha: o anel tem 16 KB e guarda as
 * ultimas ~16 KB do console (o boot cabe).  Escrita nunca bloqueia (se
 * ninguem le', o mais antigo e' sobrescrito); leitura bloqueia quando nao
 * ha' nada novo, o que dispensa poll/sleep -- este port nao tem
 * interrupcao de timer, entao Sys->sleep nao volta (port-plan §62.7).
 * Com a leitura bloqueante, o leitor dorme no kernel e acorda no wakeup
 * do print: zero espera ocupada.
 *
 * Consumidores:
 *   /dev/log      leitura = "tail -f" do console (a janela do Log da
 *                 toolbar); escrita = injeta uma linha (teste/eco de
 *                 programas: echo oi > /dev/log).
 *   /dev/logctl   escrita "clear" zera o anel; leitura devolve o estado
 *                 ("total=... oldest=... bytes=...").
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	Logsize	= 16*1024,	/* potencia de 2: o indice vira mascara */
	Logmax	= 256,		/* pedaco maximo de uma linha guardada */
};

static char	klogring[Logsize];
static Lock	kloglock;
static Rendez	klogrend;
static ulong	klogtotal;	/* bytes ja' produzidos (offset absoluto) */
static int	kloghead;	/* proximo indice de escrita */
static int	klogvalid;	/* bytes uteis no anel (<= Logsize) */

/*
 * Linha em construcao: o filtro so' decide quando chega o '\n'.  Uma
 * linha maior que Logmax e' despejada em pedacos (o primeiro pedaco leva
 * o filtro; os seguintes sao sempre guardados).
 */
static char	klogline[Logmax];
static int	kloglen;
static int	klogbol = 1;	/* 1 = inicio de linha */

static char *klogdrop[] = {
	"epd: r#",		/* 3 linhas por refresh: realimentaria a janela */
	"epd: framebuffer identico",	/* idem (cada acao que nao muda nada) */
	"flush#",		/* screen.c imprime os primeiros flushes */
	"beat: ",		/* periodico (5 s): manteria a janela refrescando */
	"vmachine: startup",	/* ruido do escalonador Dis (1 por retomada) */
};

static void
klogappend(char *s, int n)
{
	int i;

	for(i = 0; i < n; i++){
		klogring[kloghead] = s[i];
		kloghead = (kloghead + 1) & (Logsize-1);
	}
	klogtotal += n;
	klogvalid += n;
	if(klogvalid > Logsize)
		klogvalid = Logsize;
}

static int
klogfiltered(char *line, int n)
{
	int i, m;

	for(i = 0; i < nelem(klogdrop); i++){
		m = strlen(klogdrop[i]);
		if(n >= m && memcmp(line, klogdrop[i], m) == 0)
			return 1;
	}
	return 0;
}

/*
 * Entrada do console do kernel (uart.c).  Chamado com qualquer string,
 * inclusive sem '\n' no fim; monta as linhas e aplica o filtro.
 */
void
klogputs(char *s, int n)
{
	char c;
	int i, drop;

	if(n <= 0)
		return;
	lock(&kloglock);
	for(i = 0; i < n; i++){
		c = s[i];
		if(c == '\n'){
			drop = klogbol && klogfiltered(klogline, kloglen);
			if(!drop){
				klogappend(klogline, kloglen);
				klogappend("\n", 1);
			}
			kloglen = 0;
			klogbol = 1;
			continue;
		}
		if(kloglen >= Logmax-1){
			drop = klogbol && klogfiltered(klogline, kloglen);
			if(!drop)
				klogappend(klogline, kloglen);
			kloglen = 0;
			klogbol = 0;	/* o resto da linha nao tem filtro */
		}
		klogline[kloglen++] = c;
	}
	unlock(&kloglock);
	wakeup(&klogrend);
}

/*
 * Console adiado (sessao de performance): o UART a 115200 custa ~87 us por
 * byte, e o boot imprime ~7 KB de diagnostico (=~0,6 s) ANTES do primeiro
 * pixel.  `klogconsole(0)' cala o UART e deixa o texto so' no anel (16 KB,
 * cabe o boot inteiro); `klogconsole(1)' despeja o anel no UART (em ordem,
 * uma vez) e religa a saida ao vivo.  Nada de diagnostico se perde: ele
 * chega depois do primeiro refresh em vez de atrasar o desenho.
 *
 * Quem chama: main.c (cala), epd.c (despeja no fim do 1o refresh), beat.c
 * (rede de seguranca), trap.c (antes de imprimir uma falha).
 */
void
klogconsole(int on)
{
	ulong start, i;
	static char buf[2048];
	int n;

	static int busy;

	if(busy)				/* nao reentra (trap no meio do despejo) */
		return;
	if(on){
		if(!kprintmute)			/* ja' despejado */
			return;
		busy = 1;
		kprintmute = 0;
		start = klogstart();
		n = 0;
		for(i = 0; i < klogvalid && n < sizeof buf - 1; i++){
			buf[n++] = klogring[(start + i) & (Logsize-1)];
			if(n == sizeof buf - 1 || i == klogvalid-1){
				buf[n] = 0;
				uartputs(buf, n);
				n = 0;
			}
		}
		busy = 0;
	}else
		kprintmute = 1;
}

/* offset absoluto do byte mais antigo que ainda esta' no anel */
ulong
klogstart(void)
{
	ulong v;

	lock(&kloglock);
	v = klogtotal - klogvalid;
	unlock(&kloglock);
	return v;
}

static int
klogwait(void *arg)
{
	return *(ulong*)arg < klogtotal;
}

/*
 * Leitura: devolve o que houver a partir de `off' e bloqueia se `off' ja'
 * chegou no fim (o "follow" do /dev/log).
 *
 * O rread() do kernel soma o valor devolvido ao c->offset depois da
 * chamada; quando o leitor ficou para tras (o anel deu a volta) a
 * leitura comeca em klogstart() e o c->offset e' corrigido AQUI para o
 * mesmo ponto -- senao o chamador somaria n a um offset velho e a leitura
 * seguinte repetiria o mesmo trecho.
 */
long
klogread(Chan *c, void *a, long n, vlong off)
{
	ulong start, avail, want, i;
	char *p;

	if(n <= 0)
		return n;
	if(up == nil)
		return 0;
	for(;;){
		lock(&kloglock);
		start = klogtotal - klogvalid;
		if((ulong)off < start){
			lock(c);
			if((ulong)c->offset < start)
				c->offset = start;
			unlock(c);
			off = start;
		}
		avail = klogtotal - (ulong)off;
		unlock(&kloglock);
		if(avail != 0)
			break;
		/* dorme ate' um print acordar (o sleep ja' levanta Eintr se
		 * o processo for morto) */
		sleep(&klogrend, klogwait, &off);
	}
	want = n < avail ? (ulong)n : avail;
	p = a;
	for(i = 0; i < want; i++)
		p[i] = klogring[((ulong)off + i) & (Logsize-1)];
	return want;
}

/* escrita: injeta bytes no anel sem filtro (usado por echo > /dev/log) */
long
klogwrite(void *a, long n)
{
	if(n <= 0)
		return n;
	lock(&kloglock);
	klogappend(a, n);
	unlock(&kloglock);
	wakeup(&klogrend);
	return n;
}

void
klogclear(void)
{
	lock(&kloglock);
	kloghead = 0;
	klogvalid = 0;
	unlock(&kloglock);
}

/* estado para o /dev/logctl (uma linha de texto) */
int
klogstat(char *buf, int n)
{
	ulong total, valid;

	lock(&kloglock);
	total = klogtotal;
	valid = klogvalid;
	unlock(&kloglock);
	return snprint(buf, n, "total=%lud oldest=%lud bytes=%lud ring=%d\n",
		total, total-valid, valid, Logsize);
}
