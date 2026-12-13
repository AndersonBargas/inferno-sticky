/*
 * Buzzer do reTerminal Sticky: GPIO48 (Seeed "Hardware Overview" e o
 * manifest do solar_os, que declara o audio-pwm em pwm=48).
 *
 * O kernel deste port nao tem interrupcao de timer nem driver de LEDC,
 * entao o tom e' gerado por software: liga/desliga o pad com
 * microdelay(meio periodo).  Um pad ja' validado no silicio (o mesmo
 * caminho do e-ink e do touch) e um laco de microdelay nao dependem de
 * nenhum registrador novo -- preferivel a arriscar o LEDC sem como
 * testar aqui.
 *
 * O preco e' que beep() bloqueia a CPU pelo tempo pedido: sem
 * preempcao, quem chama segura o kernel.  Por isso o teto de 1000 ms e
 * um sched() a cada ~100 periodos, para o kproc do touch/epd e o shell
 * nao pararem durante um apito longo; o apito sai um pouco mais longo
 * que o pedido (o tempo dos outros processos entra no meio).
 *
 * /dev/buzzer aceita "freq ms" (ms opcional, 200 por omissao):
 *     echo 440 200 > /dev/buzzer
 * Um apito por vez: se outro processo ja' esta' apitando, o write falha
 * com "buzzer ocupado" em vez de misturar as duas ondas.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	PBUZ		= 48,
	FMIN		= 20,		/* abaixo disto nao e' tom, e' clique */
	FMAX		= 20000,
	FDEF		= 440,		/* la' 4 */
	MSDEF		= 200,
	MSMAX		= 1000,		/* teto: beep bloqueia a CPU (ver acima) */
	YIELDMS		= 10,		/* cede a CPU pelo menos a cada 10 ms */
};

static Lock	buzlk;
static int	buzbusy;
static int	lastfreq, lastms;

/*
 * Texto do /dev/buzzer: "440 200" do ultimo pedido (0 0 se nenhum).
 */
int
buzzerlast(int *freq, int *ms)
{
	lock(&buzlk);
	*freq = lastfreq;
	*ms = lastms;
	unlock(&buzlk);
	return 0;
}

/*
 * Apita: onda quadrada de `freq` Hz por `ms` ms.  Devolve 0, ou -1 se
 * outro processo ja' esta' apitando (nesse caso nada e' tocado).
 */
int
beep(int freq, int ms)
{
	int half, cycles, i, every;

	if(freq <= 0)
		freq = FDEF;
	if(freq < FMIN)
		freq = FMIN;
	if(freq > FMAX)
		freq = FMAX;
	if(ms <= 0)
		ms = MSDEF;
	if(ms > MSMAX)
		ms = MSMAX;

	lock(&buzlk);
	if(buzbusy){
		unlock(&buzlk);
		return -1;
	}
	buzbusy = 1;
	lastfreq = freq;
	lastms = ms;
	unlock(&buzlk);

	print("buzzer: %d Hz por %d ms\n", freq, ms);

	half = 500000/freq;		/* meio periodo em microdelay() */
	if(half < 2)
		half = 2;
	cycles = freq*ms/1000;		/* numero de periodos inteiros */
	if(cycles <= 0)
		cycles = 1;
	/* cede a CPU com frequencia fixa em ms (nao em periodos): com 440 Hz
	 * um periodo custa 2,3 ms, entao NSCHED=100 seriam 450 ms de console
	 * parado; agora e' no maximo YIELDMS. */
	every = YIELDMS*1000/(2*half);
	if(every < 1)
		every = 1;
	for(i = 0; i < cycles; i++){
		i2cpinset(PBUZ, 1);
		microdelay(half);
		i2cpinset(PBUZ, 0);
		microdelay(half);
		if(every == 1 || (i % every) == (every-1)){
			if(up != nil)
				sched();
		}
	}
	i2cpinset(PBUZ, 0);

	lock(&buzlk);
	buzbusy = 0;
	unlock(&buzlk);
	return 0;
}

/*
 * Chamado uma vez no boot: GPIO48 como saida em 0 (silencio).  Sempre
 * "funciona" -- nao ha' probe possivel num buzzer.
 */
int
buzzerinit(void)
{
	i2cpinconf(PBUZ, 0, 0);
	i2cpinset(PBUZ, 0);
	print("buzzer: gpio %d, tom por software (20..20000 Hz, ate' %d ms)\n", PBUZ, MSMAX);
	return 0;
}
