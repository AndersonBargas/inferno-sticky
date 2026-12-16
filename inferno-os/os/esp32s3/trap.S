/*
 * Vetores, excecoes e interrupcao de nivel 1 do Xtensa LX7 (ESP32-S3).
 *
 * Layout da tabela (XCHAL_*_VECOFS em
 * esp-idf/components/xtensa/esp32s3/include/xtensa/config/core-isa.h):
 *
 *   0x000  WindowOverflow4     0x080  WindowOverflow8    0x100  WindowOverflow12
 *   0x040  WindowUnderflow4    0x0c0  WindowUnderflow8   0x140  WindowUnderflow12
 *   0x180  nivel 2 ... 0x2c0 nivel 7 (NMI)
 *   0x300  KernelException
 *   0x340  UserException
 *   0x3c0  DoubleException
 *
 * IMPORTANTE: o S3 NAO tem vetor proprio para o nivel 1 (nao existe
 * XCHAL_INTLEVEL1_VECOFS no core-isa).  Uma interrupcao de nivel 1 entra
 * pelo vetor de excecao -- 0x300 quando PS.UM=0 (kernel), 0x340 quando
 * PS.UM=1 -- com EXCCAUSE=4 (Level1Interrupt), EPC1 = PC interrompido e o
 * a0 do interrompido preservado em EXCSAVE1 pelo proprio vetor (a primeira
 * instrucao e' `wsr a0, excsave1`).  O docs/wifi-recon.md §5 dizia
 * "VECBASE+0x40", que na verdade e' o WindowUnderflow4.
 *
 * Tudo aqui roda da IROM (o .vecbase e' o inicio da secao .irom, ver
 * linker.ld).  As instrucoes `j` alcancam os handlers deste mesmo arquivo
 * (~30 KB adiante no IROM); as chamadas a C sao l32r + callx0, como em
 * l.s.
 */

#include "trap.h"

	.section .vecbase, "ax"
	.balign	1024
	.globl	_vecbase
_vecbase:

/* ------------------------------------------------------------------ */
/*
 * ------------------------------------------------------------------
 * Janelas de registrador: derrame em tabela, sem o linkage da ABI.
 * ------------------------------------------------------------------
 *
 * O handler canonico (o mesmo na IDF e no Linux) grava a4-a7 no "fim do
 * quadro do chamador", endereco que ele acha em [SP-12] -- o slot que a
 * ABI do Xtensa chama de "caller A1 spill slot" (Zephyr descreve o layout
 * em arch/xtensa/include/xtensa_asm2_context.h: SP-16..SP-1 = slots do
 * chamador para a0..a3, e o de SP-12 e' o SP dele).  Ate' aqui eu usei
 * esse slot como "linkage" e ele NAO e' inicializado:
 *
 *   - o silicio (Sticky, round 70) deu double exception em _WindowOverflow8
 *     com vaddr=0xffffffe0, ou seja, [SP-12]==0 numa pilha nova;
 *   - o QEMU 9.2.2 tambem nao o escreve (HELPER(entry) so' mexe em
 *     regs[9] = SP - framesize);
 *   - o GCC nao emite store nenhum no prologo (so' `entry a1, N`).
 *
 * Ou seja: quem escreve esses slots e' o *chamador* windowed (parte da
 * convencao), e o nosso kernel e' call0 -- nao tem slot nenhum.  Em vez de
 * inventar um preenchimento que dependa de saber o tamanho do quadro do
 * calulado, o port derrama a janela numa TABELA indexada pelo SP da
 * propria janela:
 *
 *   indice = (SP >> 5) & 127       (SPs de quadros vivos na mesma pilha
 *                                   diferem em >= 32 bytes -> indices
 *                                   distintos; o campo sp no slot valida)
 *
 * O mesmo SP aparece no spill (a1 = SP da janela derramada) e no fill
 * (a1 = SP da janela restaurada), entao nao ha nada para inicializar e
 * nada depende do conteudo da pilha.  A validacao do SP no fill
 * transforma uma colisao (duas janelas vivas a 4 KB de distancia com o
 * mesmo resto) em mensagem de fault em vez de corrupcao silenciosa.
 *
 * Custo: 128 slots * 64 B = 8 KB de .bss (NOLOAD, nao ocupa imagem).
 * O slot guarda a0..a11 (a12..a15 nunca sao derramados: sao os
 * callee-saved que a propria janela preserva) e o SP em +48.
 */
	.org	0x000
	j	_winov4
	.org	0x040
	j	_winun4
	.org	0x080
	j	_winov8
	.org	0x0c0
	j	_winun8
	.org	0x100
	j	_winov12
	.org	0x140
	j	_winun12

/* ------------------------------------------------------------------ */
/* Niveis 2..7 e double exception: nao usados; imprimem e param. */
	.org	0x180
	movi	a2, 2
	j	_vec_fatal
	.org	0x1c0
	movi	a2, 3
	j	_vec_fatal
	.org	0x200
	movi	a2, 4
	j	_vec_fatal
	.org	0x240
	movi	a2, 5
	j	_vec_fatal
	.org	0x280
	movi	a2, 6
	j	_vec_fatal
	.org	0x2c0
	movi	a2, 7
	j	_vec_fatal

/* Kernel exception (e o nivel 1 quando PS.UM=0 -- ver o cabecalho). */
	.org	0x300
	j	_kernelvec

/* User exception (nivel 1 com PS.UM=1; hoje o kernel nunca seta UM). */
	.org	0x340
	j	_kernelvec

	.org	0x3c0
	movi	a2, 0x7f		/* double exception (bnei so' aceita 8 bits) */
	j	_vec_fatal

	.org	0x400

/* ------------------------------------------------------------------ */
	.text
	.align	4

/*
 * Entrada comum de 0x300/0x340.  Guarda o a0 do interrompido em EXCSAVE1
 * (a convencao do nivel 1) e o a1 em EXCSAVE2 (so' para o caminho de
 * excecao, que troca de pilha), le EXCCAUSE e separa:
 *
 *   4 = Level1Interrupt -> _lvl1  (dispatcher de verdade)
 *   resto               -> _exc   (falha: despeja e para)
 */
	.align	4
_kernelvec:
	wsr	a0, excsave1
	wsr	a1, excsave2
	rsr	a0, exccause
	bnei	a0, 4, .Lnotlvl1
	j	_lvl1
.Lnotlvl1:
	j	_exc

/*
 * Handler de nivel 1.  Roda na pilha do codigo interrompido (como o
 * _xt_lowint1 da IDF): o quadro guarda a janela viva a0..a15, PS, EPC1,
 * SAR e o estado dos lacos de hardware (LCOUNT/LBEG/LEND) -- o C
 * interrompido pode estar no meio de um `loop` e/ou de um shift com SAR.
 *
 * Depois de salvar, PS vai para INTLEVEL=1 + WOE=1 (EXCM=0): o C do
 * dispatcher pode chamar codigo windowed (ROM) e uma WindowOverflow dentro
 * do handler nao vira double exception.
 */
	.align	4
_lvl1:
	mov	a0, a1			/* a0 = SP do interrompido (a0 real esta' em EXCSAVE1) */
	/*
	 * U_FRAME bytes de quadro MAIS 16 de folga: os 16 bytes logo abaixo
	 * do SP sao a "base save area" do contexto interrompido, onde o
	 * handler de WindowOverflow pode ter derramado a janela viva (a0-a3
	 * do call4/call8).  Se o ISR comecasse o quadro em SP-96 ele
	 * sobrescrevia essa area -- o retw do interrompido restauraria lixo
	 * (foi o double exception do teste de janela com o tick ligado).
	 */
	addi	a1, a1, -(U_FRAME+16)
	s32i	a0, a1, U_A1
	rsr	a0, excsave1
	s32i	a0, a1, U_A0
	s32i	a2, a1, U_A2
	s32i	a3, a1, U_A3
	s32i	a4, a1, U_A4
	s32i	a5, a1, U_A5
	s32i	a6, a1, U_A6
	s32i	a7, a1, U_A7
	s32i	a8, a1, U_A8
	s32i	a9, a1, U_A9
	s32i	a10, a1, U_A10
	s32i	a11, a1, U_A11
	s32i	a12, a1, U_A12
	s32i	a13, a1, U_A13
	s32i	a14, a1, U_A14
	s32i	a15, a1, U_A15
	rsr	a0, ps
	s32i	a0, a1, U_PS
	rsr	a0, epc1
	s32i	a0, a1, U_PC
	rsr	a0, sar
	s32i	a0, a1, U_SAR
	rsr	a0, lcount
	s32i	a0, a1, U_LCOUNT
	rsr	a0, lbeg
	s32i	a0, a1, U_LBEG
	rsr	a0, lend
	s32i	a0, a1, U_LEND

	/*
	 * PS para o C: INTLEVEL=1, EXCM=0, WOE=1, e o resto (OWB, CALLINC,
	 * UM, RING) PRESERVADO do contexto interrompido.  Zerar OWB/CALLINC
	 * aqui (como faz o _xt_lowint1 da IDF, que logo em seguida derrama a
	 * janela e zera o WINDOWBASE) deixa PS e WINDOWBASE incompativeis
	 * quando a janela esta' rotacionada: no retorno o proximo
	 * entry/retw do codigo windowed calcula uma janela errada e o
	 * silicio entra em double exception.  Foi o que aconteceu no teste
	 * de 24 call8 com o tick ligado (WINDOWBASE != 0 no ISR).
	 */
	movi	a2, -16
	and	a0, a0, a2		/* limpa INTLEVEL */
	addi	a0, a0, 1		/* INTLEVEL = 1 */
	movi	a2, -17
	and	a0, a0, a2		/* limpa EXCM */
	movi	a2, 1
	slli	a2, a2, 18		/* WOE */
	or	a0, a0, a2
	wsr	a0, ps
	rsync

	mov	a2, a1			/* Ureg* = &quadro */
	l32r	a0, .Ldispatcher
	callx0	a0

	/* Volta exatamente o contexto interrompido. */
	l32i	a0, a1, U_PS
	wsr	a0, ps
	l32i	a0, a1, U_PC
	wsr	a0, epc1
	l32i	a2, a1, U_SAR
	wsr	a2, sar
	l32i	a2, a1, U_LCOUNT
	wsr	a2, lcount
	l32i	a2, a1, U_LBEG
	wsr	a2, lbeg
	l32i	a2, a1, U_LEND
	wsr	a2, lend
	l32i	a2, a1, U_A2
	l32i	a3, a1, U_A3
	l32i	a4, a1, U_A4
	l32i	a5, a1, U_A5
	l32i	a6, a1, U_A6
	l32i	a7, a1, U_A7
	l32i	a8, a1, U_A8
	l32i	a9, a1, U_A9
	l32i	a10, a1, U_A10
	l32i	a11, a1, U_A11
	l32i	a12, a1, U_A12
	l32i	a13, a1, U_A13
	l32i	a14, a1, U_A14
	l32i	a15, a1, U_A15
	l32i	a0, a1, U_A0
	l32i	a1, a1, U_A1
	rsync
	rfe

/*
 * Excecao de verdade (LoadStoreError, IllegalInstruction, ...): usa a
 * pilha dedicada _exc_stack (o SP do falho pode ser lixo) e chama
 * exchandler, que imprime e para.
 */
	.align	4
_exc:
	/*
	 * A load or store that faults inside code generated by the Dis JIT
	 * (PSRAM seen by the instruction bus, 0x42800000-0x42FFFFFF) is a
	 * Limbo nil dereference: resume at jitfault, which raises the Dis
	 * exception from the faulting context.  EXCSAVE3 is scratch here
	 * (only the window handlers use it, and none can run now).
	 */
	wsr	a2, excsave3
	rsr	a2, epc1
	extui	a2, a2, 23, 9
	movi	a0, 0x85		/* 0x42800000 >> 23 */
	bne	a2, a0, .Lnotjit
	rsr	a2, exccause
	beqi	a2, 3, .Ljitfault	/* load/store error */
	beqi	a2, 2, .Lnotjit		/* (instruction fetch: a real bug) */
	movi	a0, 28			/* load prohibited */
	beq	a2, a0, .Ljitfault
	movi	a0, 29			/* store prohibited */
	beq	a2, a0, .Ljitfault
	movi	a0, 9			/* unaligned */
	beq	a2, a0, .Ljitfault
	j	.Lnotjit
.Ljitfault:
	rsr	a2, epc1
	l32r	a0, .Ljitfaultpc
	s32i	a2, a0, 0
	rsr	a2, excvaddr
	s32i	a2, a0, 4
	rsr	a2, exccause
	s32i	a2, a0, 8
	l32r	a2, .Ljitresume
	wsr	a2, epc1
	rsr	a2, excsave3
	rsr	a0, excsave1
	rsync
	rfe
.Lnotjit:
	rsr	a2, excsave3
	l32r	a1, .Lexcstack
	addi	a1, a1, -U_FRAME
	rsr	a0, excsave2
	s32i	a0, a1, U_A1
	rsr	a0, excsave1
	s32i	a0, a1, U_A0
	s32i	a2, a1, U_A2
	s32i	a3, a1, U_A3
	s32i	a4, a1, U_A4
	s32i	a5, a1, U_A5
	s32i	a6, a1, U_A6
	s32i	a7, a1, U_A7
	s32i	a8, a1, U_A8
	s32i	a9, a1, U_A9
	s32i	a10, a1, U_A10
	s32i	a11, a1, U_A11
	s32i	a12, a1, U_A12
	s32i	a13, a1, U_A13
	s32i	a14, a1, U_A14
	s32i	a15, a1, U_A15
	rsr	a0, exccause
	s32i	a0, a1, U_CAUSE
	rsr	a0, epc1
	s32i	a0, a1, U_PC
	rsr	a0, excvaddr
	s32i	a0, a1, U_VADDR
	rsr	a0, ps
	s32i	a0, a1, U_PS
	mov	a2, a1
	l32r	a0, .Lexchandler
	callx0	a0
1:	j	1b

/*
 * Vetores de nivel 2..7 e double exception.  Recebem o codigo em a2 e o
 * PC/vaddr em EPC1/EXCVADDR.  Troca para a pilha de excecao antes de
 * chamar C (no double exception o SP pode ser invalido).
 */
	.align	4
_vec_fatal:
	/* no double exception o PC esta' em DEPC (EPC1 fica velho): le'
	 * sempre e o C decide pelo codigo */
	rsr	a5, depc
	l32r	a1, .Lexcstack
	addi	a1, a1, -32
	rsr	a3, epc1
	rsr	a4, excvaddr
	l32r	a0, .Lfatalfault
	callx0	a0
2:	j	2b


/* ------------------------------------------------------------------ */
/*
 * Handlers de janela: pilha LIFO de derrame (ver o bloco la' em cima).
 *
 * O indice NAO vem de nenhum registrador da janela: spill e fill sao
 * empilhados/desempilhados numa pilha global, e a base (WINDOWBASE) de
 * cada entrada e' conferida no fill.  Foi o que resolveu o problema de o
 * mesmo slot fisico ser reutilizado por janelas mais fundas (o SP lido no
 * fill nao e' o da janela que foi derramada).
 *
 * Rodam com EXCM=1; usam EXCSAVE2/3 como rascunho (EXCSAVE1 e' do vetor
 * de nivel 1, que ja' copiou o a0 para o quadro).  Nao tocam a2..a15.
 */
	.align	4
	.globl	_winov4
_winov4:
	wsr	a0, excsave2
	wsr	a1, excsave3
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	bltui	a1, 128, 1f
	j	.Lspillbad
1:
	addi	a1, a1, 1
	s32i	a1, a0, 0
	addi	a1, a1, -1
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	rsr	a1, excsave2
	s32i	a1, a0, 0
	rsr	a1, excsave3
	s32i	a1, a0, 4
	rsr	a1, windowbase
	s32i	a1, a0, 48
	rsr	a1, epc1		/* diagnostico: quem derramou */
	s32i	a1, a0, 52
	s32i	a2, a0, 8
	s32i	a3, a0, 12
	rsr	a1, excsave3
	rfwo

	.align	4
	.globl	_winun4
_winun4:
	wsr	a0, excsave2
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	beqz	a1, .Lspillbad
	addi	a1, a1, -1
	s32i	a1, a0, 0
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	l32i	a1, a0, 48
	rsr	a2, windowbase
	bne	a1, a2, .Lspillbad
	l32i	a2, a0, 8
	l32i	a3, a0, 12
	l32i	a1, a0, 4
	l32i	a0, a0, 0
	rfwu

	.align	4
	.globl	_winov8
_winov8:
	wsr	a0, excsave2
	wsr	a1, excsave3
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	bltui	a1, 128, 1f
	j	.Lspillbad
1:
	addi	a1, a1, 1
	s32i	a1, a0, 0
	addi	a1, a1, -1
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	rsr	a1, excsave2
	s32i	a1, a0, 0
	rsr	a1, excsave3
	s32i	a1, a0, 4
	rsr	a1, windowbase
	s32i	a1, a0, 48
	rsr	a1, epc1		/* diagnostico: quem derramou */
	s32i	a1, a0, 52
	s32i	a2, a0, 8
	s32i	a3, a0, 12
	s32i	a4, a0, 16
	s32i	a5, a0, 20
	s32i	a6, a0, 24
	s32i	a7, a0, 28
	rsr	a1, excsave3
	rfwo

	.align	4
	.globl	_winun8
_winun8:
	wsr	a0, excsave2
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	beqz	a1, .Lspillbad
	addi	a1, a1, -1
	s32i	a1, a0, 0
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	l32i	a1, a0, 48
	rsr	a2, windowbase
	bne	a1, a2, .Lspillbad
	l32i	a2, a0, 8
	l32i	a3, a0, 12
	l32i	a4, a0, 16
	l32i	a5, a0, 20
	l32i	a6, a0, 24
	l32i	a7, a0, 28
	l32i	a1, a0, 4
	l32i	a0, a0, 0
	rfwu

	.align	4
	.globl	_winov12
_winov12:
	wsr	a0, excsave2
	wsr	a1, excsave3
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	bltui	a1, 128, 1f
	j	.Lspillbad
1:
	addi	a1, a1, 1
	s32i	a1, a0, 0
	addi	a1, a1, -1
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	rsr	a1, excsave2
	s32i	a1, a0, 0
	rsr	a1, excsave3
	s32i	a1, a0, 4
	rsr	a1, windowbase
	s32i	a1, a0, 48
	rsr	a1, epc1		/* diagnostico: quem derramou */
	s32i	a1, a0, 52
	s32i	a2, a0, 8
	s32i	a3, a0, 12
	s32i	a4, a0, 16
	s32i	a5, a0, 20
	s32i	a6, a0, 24
	s32i	a7, a0, 28
	s32i	a8, a0, 32
	s32i	a9, a0, 36
	s32i	a10, a0, 40
	s32i	a11, a0, 44
	rsr	a1, excsave3
	rfwo

	.align	4
	.globl	_winun12
_winun12:
	wsr	a0, excsave2
	l32r	a0, .Lspillp
	l32i	a0, a0, 0		/* tabela do processo atual */
	l32i	a1, a0, 0
	beqz	a1, .Lspillbad
	addi	a1, a1, -1
	s32i	a1, a0, 0
	slli	a1, a1, 6
	addi	a0, a0, 64		/* entradas depois do cabecalho */
	add	a0, a0, a1
	l32i	a1, a0, 48
	rsr	a2, windowbase
	bne	a1, a2, .Lspillbad
	l32i	a2, a0, 8
	l32i	a3, a0, 12
	l32i	a4, a0, 16
	l32i	a5, a0, 20
	l32i	a6, a0, 24
	l32i	a7, a0, 28
	l32i	a8, a0, 32
	l32i	a9, a0, 36
	l32i	a10, a0, 40
	l32i	a11, a0, 44
	l32i	a1, a0, 4
	l32i	a0, a0, 0
	rfwu

/*
 * Stack cheia/vazia, base trocada (spill e fill fora de ordem) ou uma
 * janela que o hardware restaurou sem nunca ter sido derramada: fault
 * alto e claro em vez de registrador corrompido.  epc1/vaddr levam os
 * dois valores comparados (base esperada x atual) para o log.
 */
	.align	4
.Lspillbad:
	mov	a3, a1			/* base gravada no slot */
	mov	a4, a2			/* base atual (WINDOWBASE) */
	/* a1 pode estar clobberado aqui (pilha de derrame cheia/vazia):
	 * troca para a pilha de excecao antes de chamar C. */
	l32r	a1, .Lexcstack
	addi	a1, a1, -32
	l32r	a0, .Lfatalfault
	movi	a2, 0x40		/* codigo: derrame de janela inconsistente */
	rsr	a5, epc1		/* PC da instrucao que derramou/encheu */
	callx0	a0
1:	j	1b

/*
 * Resumed here (normal context, the JIT's registers intact: a12 = &R,
 * a13 = the Dis frame) after a fault in generated code: point R.PC
 * just past the faulting instruction and R.FP at the frame, as the
 * exception search expects, and raise "dereference of nil".
 */
	.text
	.align	4
	.globl	jitresume
jitresume:
	l32r	a8, .Ljitfaultpc
	l32i	a8, a8, 0
	addi	a8, a8, 1
	s32i	a8, a12, 0		/* R.PC */
	s32i	a13, a12, 8		/* R.FP */
	l32r	a8, .Ljitnil
	callx0	a8
3:	j	3b

	.section .literal.vec, "a"
	.align	4
.Ljitfaultpc:
	.word	jitfaultpc
.Ljitresume:
	.word	jitresume
.Ljitnil:
	.word	jitnil
.Lexcstack:
	.word	_exc_stack_top
.Ldispatcher:
	.word	intrdispatch
.Lexchandler:
	.word	exchandler
.Lfatalfault:
	.word	fatalfault
.Lspillp:
	.word	_winspillp

	.section .bss.exc, "aw", @nobits
	.align	16
_exc_stack:
	.space	4096
	.globl	_exc_stack_top
_exc_stack_top:

/*
 * Tabelas de derrame POR PROCESSO.  Uma tabela = cabecalho de 64 B (o
 * contador no word 0) + 128 entradas de 64 B.  `_winspillp` aponta a
 * tabela do processo que esta' rodando; o sched() troca o ponteiro
 * (winspill_switch, port/proc.c).  Antes era uma pilha global unica: um
 * processo que bloqueava com janelas ja' derramadas deixava as entradas
 * dele la', outro processo windowed empilhava por cima, e o fill do
 * primeiro desempilhava a entrada errada -- no silicio, o scan do WiFi
 * (ppTask + kproc do timer + kproc do scan) encheu as 128 entradas
 * (fault codigo 0x40 com a1=0x80, rodada 7).  Esta e' a tabela padrao:
 * boot, processos que nunca bloqueiam dentro do blob e ISRs (que empilham
 * e desempilham na tabela de quem foi interrompido, sempre balanceado).
 */
	.section .bss.spill, "aw", @nobits
	.align	64
	.globl	_winspilldef
_winspilldef:
	.space	64+128*64

	.section .data
	.align	4
	.globl	_winspillp
_winspillp:
	.word	_winspilldef
