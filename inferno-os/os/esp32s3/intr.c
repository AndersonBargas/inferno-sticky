/*
 * Controlador de interrupcoes do ESP32-S3.
 *
 * O Xtensa tem 32 linhas de interrupcao (INTENABLE/INTERRUPT) e cada
 * periferico chega numa delas pela "matriz de interrupcoes" (bloco
 * INTERRUPT em 0x600C2000: um registrador _MAP por fonte, 5 bits com a
 * linha de CPU).  O nivel (1..7) NAO e' configuravel: vem fixo do core
 * (XCHAL_INTn_LEVEL no core-isa.h).  Neste port s'o usamos nivel 1 --
 * e' o nivel que o blob de WiFi usa (MAC na linha 0, BB na linha 4 no
 * IDF; o blob escolhe as dele em _set_intr) e o unico que um handler C
 * consegue atender sem trocar de pilha.
 *
 * O nivel 1 do S3 nao tem vetor proprio: entra pelo vetor de excecao com
 * EXCCAUSE=4 (ver o cabecalho do trap.S).  O trap.S salva o contexto e
 * chama intrdispatch(), que le INTERRUPT & INTENABLE & mascara do nivel 1
 * e chama o handler de cada linha, do bit mais alto para o mais baixo
 * (no Xtensa o numero maior tem prioridade dentro do nivel).
 *
 * Nada aqui chama print()/lock() que possam ser tomados pelo codigo
 * interrompido: um ISR que espera um lock segurado pelo processo
 * interrompido trava a maquina (single core).  O dispatcher usa
 * canlock()/nada; o relogio usa canlock() no seu proprio lock.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

#include "trap.h"

enum {
	INTMATRIX	= 0x600C2000,	/* bloco INTERRUPT (core 0) */

	/* fontes (soc/interrupts.h) que este port conhece */
	SrcSystimer0	= 57,		/* ETS_SYSTIMER_TARGET0_INTR_SOURCE */

	/* mascara do nivel 1 (XCHAL_INTLEVEL1_MASK) */
	Level1Mask	= 0x000637FF,
};

/* um registrador _MAP por fonte, 5 bits com a linha de CPU */
#define	INTMAP(f)	(INTMATRIX + 4*(f))

typedef struct Sintr Sintr;
struct Sintr {
	void	(*f)(Ureg*, void*);
	void	*arg;
	char	*name;
	int	level;
	ulong	count;
};

static Sintr	intrtab[NINTR];
static Lock	intrlock;		/* so' para (re)instalar handler */
static ulong	intrpending;		/* ultimo INTERRUPT lido (diagnostico) */

ulong	intrspurious;			/* linhas sem handler / que nao drenaram */
ulong	intrstuck;			/* handler chamado e o bit continuou setado */

/* ------------------------------------------------------------------ */
/* acesso aos registradores especiais do core */

static ulong
getps(void)
{
	ulong v;

	asm volatile("rsr %0, ps" : "=r"(v));
	return v;
}

ulong
intrgetenable(void)
{
	ulong v;

	asm volatile("rsr %0, intenable" : "=r"(v));
	return v;
}

void
intrsetenable(ulong v)
{
	asm volatile("wsr %0, intenable; rsync" :: "r"(v));
}

ulong
intrgetpending(void)
{
	ulong v;

	asm volatile("rsr %0, interrupt" : "=r"(v));
	return v;
}

/* limpa o pendente das fontes de borda/software (as de nivel sao drenadas
 * no periferico; escrever aqui nelas e' inofensivo) */
void
intrclear(int irq, int type)
{
	USED(type);
	if(irq < 0 || irq >= NINTR)
		return;
	asm volatile("wsr %0, intclear; rsync" :: "r"(1UL<<irq));
}

int
intrlevel(int irq)
{
	if(irq < 0 || irq >= NINTR)
		return 0;
	return intrtab[irq].level;
}

ulong
intrgetps(void)
{
	return getps();
}

/* ------------------------------------------------------------------ */
/* matriz de interrupcoes: fonte do periferico -> linha de CPU */

/*
 * Teste do caminho de interrupcao sem periferico nenhum: seta um bit no
 * INTSET (interrupcao de software, nivel 1 nas linhas 0..10) e le' o
 * INTERRUPT de volta.  Separar isto do resto diz se o problema esta' no
 * core (SR/vetor) ou na matriz/Periferico.  Roda mascarado: s'o' testa o
 * registrador, nao o dispatcher.
 */
ulong
intrswtest(int line)
{
	ulong p, e;

	if(line < 0 || line >= NINTR)
		return 0;
	e = intrgetenable();
	intrsetenable(e | (1UL<<line));
	asm volatile("wsr %0, intset; rsync" :: "r"(1UL<<line));
	p = intrgetpending();
	asm volatile("wsr %0, intclear; rsync" :: "r"(1UL<<line));
	intrsetenable(e);
	return p;
}

int
intrroute(int source, int line)
{
	if(source < 0 || source > 95 || line < 0 || line >= NINTR)
		return -1;
	*(volatile ulong*)INTMAP(source) = line;
	return 0;
}

int
intrgetroute(int source)
{
	if(source < 0 || source > 95)
		return -1;
	return *(volatile ulong*)INTMAP(source) & 0x1f;
}

/* ------------------------------------------------------------------ */

void
intrinit(void)
{
	int i;

	/* tabela de niveis (constante do core) */
	for(i = 0; i < NINTR; i++){
		if(Level1Mask & (1UL<<i))
			intrtab[i].level = 1;
		else if(i == 14)
			intrtab[i].level = 7;	/* NMI */
		else
			intrtab[i].level = 0;	/* nivel >1: nao suportado ainda */
		intrtab[i].f = nil;
		intrtab[i].arg = nil;
		intrtab[i].name = nil;
		intrtab[i].count = 0;
	}
	/* comeca com tudo mascarado; cada driver liga a sua linha */
	intrsetenable(0);
	intrpending = 0;
	intrspurious = 0;
	intrstuck = 0;
}

/*
 * Instala o handler de uma linha SEM tocar no INTENABLE.  E' o
 * xt_set_interrupt_handler da IDF, que o shim do WiFi usa em `_set_isr`:
 * no IDF quem liga a linha e' `_ints_on` (esp_cpu_intr_enable), e a ordem
 * importa -- registrar o handler nao pode disparar nada.
 */
void
intrsethandler(int irq, void (*f)(Ureg*, void*), void *arg)
{
	if(irq < 0 || irq >= NINTR){
		print("intrsethandler: irq %d fora da tabela\n", irq);
		return;
	}
	lock(&intrlock);
	intrtab[irq].f = f;
	intrtab[irq].arg = arg;
	unlock(&intrlock);
}

/*
 * Instala o handler de uma linha de CPU e liga a linha no INTENABLE.
 * O argumento `name' segue a assinatura do port (indice/nome do vetor);
 * hoje e' so' rotulo.
 */
void
intrenable(int irq, void (*f)(Ureg*, void*), void *arg, int name)
{
	if(irq < 0 || irq >= NINTR){
		print("intrenable: irq %d fora da tabela\n", irq);
		return;
	}
	lock(&intrlock);
	intrtab[irq].f = f;
	intrtab[irq].arg = arg;
	USED(name);
	unlock(&intrlock);
	intrclear(irq, 0);
	intrsetenable(intrgetenable() | (1UL<<irq));
}

void
intrdisable(int irq, void (*f)(Ureg*, void*), void *arg, int name)
{
	USED(f, arg, name);
	if(irq < 0 || irq >= NINTR)
		return;
	intrsetenable(intrgetenable() & ~(1UL<<irq));
	lock(&intrlock);
	intrtab[irq].f = nil;
	intrtab[irq].arg = nil;
	unlock(&intrlock);
}

/* liga/desliga uma linha sem mexer no handler (equivalente ao
 * xt_ints_on/xt_ints_off da IDF, usado pelo shim do WiFi) */
ulong
ints_on(ulong mask)
{
	ulong old;

	old = intrgetenable();
	intrsetenable(old | mask);
	return old;
}

ulong
ints_off(ulong mask)
{
	ulong old;

	old = intrgetenable();
	intrsetenable(old & ~mask);
	return old;
}

ulong
intrcount(int irq)
{
	if(irq < 0 || irq >= NINTR)
		return 0;
	return intrtab[irq].count;
}

/* ------------------------------------------------------------------ */
/*
 * Dispatcher do nivel 1, chamado pelo trap.S com o Ureg do contexto
 * interrompido.  Roda com PS.INTLEVEL=1 e EXCM=0 (ver trap.S), entao
 * nivel 1 nao aninha mas um WindowOverflow/Underflow dentro do handler
 * funciona.
 */
void
intrdispatch(Ureg *ur)
{
	ulong pend, en;
	int i, n;
	Sintr *h;
	void (*f)(Ureg*, void*);
	void *arg;

	en = intrgetenable() & Level1Mask;
	n = 0;
	for(;;){
		pend = intrgetpending() & en;
		intrpending = pend;
		if(pend == 0)
			break;
		if(++n > 64){
			/* fonte de nivel que nao drena: sair em vez de travar o
			 * kernel (o bit continua pendente e volta no proximo
			 * ciclo; o contador denuncia). */
			intrstuck++;
			break;
		}
		/* bit mais alto primeiro = maior prioridade no Xtensa */
		for(i = NINTR-1; i >= 0; i--)
			if(pend & (1UL<<i))
				break;
		if(i < 0)
			break;
		h = &intrtab[i];
		f = h->f;
		arg = h->arg;
		if(f == nil){
			/* ninguem atendeu: mascara a linha para o kernel nao
			 * ficar preso reentrando nela. */
			intrspurious++;
			intrsetenable(intrgetenable() & ~(1UL<<i));
			en &= ~(1UL<<i);
			intrclear(i, 0);
			continue;
		}
		h->count++;
		f(ur, arg);
	}

	/* lacos de clock podem ter acordado processos; a preempcao (se
	 * ligada) e' decidida no handler do relogio, nao aqui. */
}

/* ------------------------------------------------------------------ */
/* saida pelo console sem lock/fmt: usavel de ISR (ver uart.c) */

void
intrputs(char *s)
{
	while(*s)
		uartputc(*s++);
}

void
intrhexputs(ulong v)
{
	int i, d;

	for(i = 28; i >= 0; i -= 4){
		d = (v >> i) & 0xf;
		uartputc(d < 10 ? '0'+d : 'a'+d-10);
	}
}

void
intrdecputs(ulong v)
{
	char b[12];
	int i;

	i = sizeof(b);
	b[--i] = 0;
	do{
		b[--i] = '0' + v%10;
		v /= 10;
	}while(v != 0 && i > 0);
	intrputs(&b[i]);
}

/*
 * Saida de emergencia para os vetores que nao deveriam acontecer
 * (niveis 2..7, double exception).  Sem print(): s'o' UART cru, porque
 * aqui o estado do kernel e' desconhecido.
 */
void
fatalfault(int code, ulong epc, ulong vaddr, ulong depc)
{
	ulong ps, wb, ws;

	asm volatile("rsr %0, ps" : "=r"(ps));
	asm volatile("rsr %0, windowbase" : "=r"(wb));
	asm volatile("rsr %0, windowstart" : "=r"(ws));

	intrputs("\n*** fault: ");
	if(code == 0x7f){
		intrputs("double exception depc=");
		intrhexputs(depc);
	}else{
		intrputs("nivel ");
		intrdecputs(code);
	}
	intrputs(" epc1=");
	intrhexputs(epc);
	intrputs(" vaddr=");
	intrhexputs(vaddr);
	intrputs("\n     ps=");
	intrhexputs(ps);
	intrputs(" wb=");
	intrdecputs(wb);
	intrputs(" ws=");
	intrhexputs(ws);
	intrputs(" ticks=");
	intrdecputs(m->ticks);
	intrputs(" irqs=");
	intrdecputs(clockirqs);
	intrputs(" spurious=");
	intrdecputs(intrspurious);
	intrputs(" stuck=");
	intrdecputs(intrstuck);
	intrputs("\n");
	for(;;)
		;
}
