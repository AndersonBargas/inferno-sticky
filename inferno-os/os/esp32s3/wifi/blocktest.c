/*
 * wifi/blocktest.c -- parte WINDOWED do autoteste de bloqueio.
 *
 * Este arquivo e' compilado com -mabi=windowed de proposito (como o
 * wtest.c do §69.4): a chamada a `wbt_run` vem por `psram_romcall`
 * (call8 -> entry, janela 0 -> 2) e a chamada a `wbt_tramp` e' outro
 * call8 (janela 2 -> 4).  E' exatamente a profundidade da ppTask no
 * `_queue_recv` (o unico ponto de bloqueio da cadeia, §86.9).
 *
 * Nao chame NENHUMA funcao do kernel daqui: o kernel e' call0 e a ABI
 * nao bate.  So' o wbt_tramp (windowed, em wblock.S), que por sua vez
 * chama o callback call0.
 */

extern int	wbt_tramp(void *fn, void *arg);

int
wbt_run(void *fn, void *arg)
{
	int r;

	r = wbt_tramp(fn, arg);
	return r + 1;
}
