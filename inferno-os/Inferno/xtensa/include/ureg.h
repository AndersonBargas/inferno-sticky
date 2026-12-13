/*
 * Ureg do Xtensa (ESP32-S3): o quadro que trap.S monta na entrada de uma
 * interrupcao de nivel 1 ou de uma excecao.  Os offsets estao em
 * os/esp32s3/trap.h (U_*) e o trap.c confere os dois no build.
 *
 * Diferente do Ureg do x86, aqui os registradores tem nome de verdade
 * (a0..a15) porque o assembler e o C precisam falar a mesma lingua.
 */
typedef struct Ureg {
	uint	a0;
	uint	a1;			/* SP do contexto interrompido */
	uint	a2;
	uint	a3;
	uint	a4;
	uint	a5;
	uint	a6;
	uint	a7;
	uint	a8;
	uint	a9;
	uint	a10;
	uint	a11;
	uint	a12;
	uint	a13;
	uint	a14;
	uint	a15;
	uint	ps;
	uint	pc;			/* EPC1 */
	uint	sar;
	uint	lcount;
	uint	lbeg;
	uint	lend;
	uint	cause;			/* EXCCAUSE (so' no caminho de excecao) */
	uint	vaddr;			/* EXCVADDR (so' no caminho de excecao) */
} Ureg;
