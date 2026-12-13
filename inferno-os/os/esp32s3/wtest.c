/*
 * Teste sintetico de window overflow/underflow (round 69).
 *
 * ESTE ARQUIVO E' COMPILADO NA ABI WINDOWED de proposito (regra propria no
 * Makefile, -mabi=windowed): cada chamada recursiva vira `entry` + `call8`
 * e o arquivo de janelas do LX7 tem 64 registradores = 8 call8 aninhados.
 * Com 24 niveis o nono call8 precisa do WindowOverflow8, e a volta inteira
 * passa pelo WindowUnderflow8 -- os dois handlers do trap.S.
 *
 * Cada nivel confere, depois do retorno do filho, que os seus quatro
 * locais (que o compilador poe em registradores callee-saved, portanto na
 * janela) continuam intactos, e que o filho devolveu exatamente o valor
 * passado.  Qualquer corrupcao de janela vira -1/-2 em vez de silencio.
 *
 * Nao chama nenhuma funcao call0 e nao toca em dados globais: so'
 * aritmetica inteira, para poder rodar com a janela rotacionada sem
 * depender do resto do kernel.
 */

int
wtest(int n, int seed)
{
	int a, b, c, d, x, r;

	a = seed + n;
	b = seed ^ (n * 0x01010101);
	c = n * 7 + 3;
	d = (seed >> 3) + n;
	x = (a + b) ^ (c + d);
	if(n <= 0)
		return seed;
	r = wtest(n - 1, x);
	if(((a + b) ^ (c + d)) != x)
		return -1;		/* locais corrompidos no call8 */
	if(r != x)
		return -2;		/* o filho nao devolveu o argumento */
	return seed;
}
