/*
 * Driver do teste de janela (round 69).  Ver wtest.c para o lado
 * windowed; aqui e' tudo call0.
 *
 * psram_romcall monta a janela e faz callx8: e' o mesmo caminho que o
 * kernel usa para chamar a ROM/PSRAM.  O teste entra por ele com 24
 * niveis de recursao -- o nono call8 estoura as 8 janelas do LX7 e passa
 * pelos handlers do trap.S.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

#ifndef WTESTDEPTH
#define WTESTDEPTH 24
#endif

extern ulong	psram_romcall(void *fn, ulong *args, ulong *save);
extern int	wtest(int n, int seed);
void	wmems32test(void);

int	wintestfail;

/*
 * Roda o teste uma vez.  Devolve 0 se os 24 niveis voltaram com os
 * registradores intactos, -1/-2 (do wtest) ou -3 (o callx8 nao voltou o
 * argumento) se algo se perdeu.
 */
int
wintestrun(void)
{
	ulong args[4], save[4];
	int r;

	args[0] = WTESTDEPTH;
	args[1] = 0x5a5a1234;
	args[2] = 0;
	args[3] = 0;
	save[0] = save[1] = save[2] = save[3] = 0;

	r = (int)psram_romcall((void*)wtest, args, save);
	if(r != (int)args[1])
		return r < 0 ? r : -3;
	return 0;
}

/* kproc do teste: 200 voltas com o relogio interrompendo no meio */
void
wintestkproc(void *arg)
{
	int i, r, nfail;

	USED(arg);
	{
		ulong sp;
		asm volatile("mov %0, a1" : "=r"(sp));
		print("wintest: sp=%p alinhado=%d\n", sp, (sp & 15) == 0);
	}
	nfail = 0;
	for(i = 0; i < 200; i++){
		r = wintestrun();
		if(r != 0){
			nfail++;
			if(nfail <= 4)
				print("wintest: volta %d falhou r=%d\n", i, r);
		}
		delay(5);
		sched();		/* deixa o tick entrar entre as voltas */
	}
	wintestfail = nfail;
	print("wintest: 24 call8 x 200 voltas: %s (%d falhas)\n",
		nfail == 0 ? "ok" : "FALHOU", nfail);
	for(;;){
		delay(100);
		sched();
	}
}

