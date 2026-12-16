/*
 * wifi/wblock.S -- bloqueio de verdade dentro de uma janela de registrador.
 *
 * O blob e' WINDOWED; o kernel e' call0.  Quando uma funcao da vtable
 * bloqueia (a ppTask no `_queue_recv`, um `_semphr_take` com espera), o
 * processo tem uma cadeia de janelas VIVAS (uma por `entry` do blob) e o
 * `setlabel/gotolabel` do Inferno nao conhece WINDOWBASE: trocar de
 * processo ali perderia os registradores.
 *
 * Este arquivo resolve isso salvando TODAS as janelas vivas (0..WINDOWBASE)
 * numa area por processo, trocando para uma pilha privada em WINDOWBASE=0 e
 * dormindo no `sleep`/`tsleep` do kernel (que ja' e' o caminho normal, feito
 * em call0).  Ao voltar, restaura as janelas e o PS e devolve o controle
 * para a implementacao call0 da vtable, que retorna ao blob.
 *
 * Layout de Wsave (ver wifi/osi_block.c; os offsets sao conferidos no build):
 *
 *     0    wptr[16]      ponteiro para regs[k] (para o `s32i` caber em 8 bits)
 *     64   wb            WINDOWBASE no momento do bloqueio
 *     68   mask          WINDOWSTART a restaurar (bits 0..wb)
 *     72   ps            PS (INTLEVEL/WOE/...) do contexto bloqueado
 *     76   result        preenchido pelo helper (0 = timeout, 1 = condicao)
 *     80   ssp           pilha privada (topo - 32)
 *     84   fn            helper a chamar em WINDOWBASE=0
 *     128  regs[16][16]  janelas salvas (so' 0..wb sao restauradas)
 *
 * Cada janela k < W so' precisa de a0..a7: para um `call8` a janela do
 * chamado e' a do chamador +8, entao a8..a15 do chamador foram consumidos
 * pelo filho (sao argumentos).  A janela 0 e' especial (o kernel e' call0):
 * a0,a1 e a12..a15 (callee-saved) tambem sao vivos.  A janela W (a atual)
 * e' restaurada inteira.
 */

	.section .text.wblock, "ax"
	.align	4

/*
 * As tabelas de desvio ficam ANTES do codigo: o `l32r` do Xtensa so'
 * alcanca literais para TRAS (offset negativo).  Elas sao dados num
 * segmento executavel, mas o fluxo nunca cai aqui (a secao e' alcancada
 * por chamada).
 */
.Ltrsave_p:
	.word	wifi_trace_save
.Ltrslot_p:
	.word	wifi_osi_lastslot
.Ltrprint_p:
	.word	wifi_trace_print
.Lsavejt_p:
	.word	.Lsavejt
.Lrestjt_p:
	.word	.Lrestjt
.Lsavejt:
	.word	.Lsave0, .Lsave1, .Lsave2, .Lsave3
	.word	.Lsave4, .Lsave5, .Lsave6, .Lsave7
	.word	.Lsave8, .Lsave9, .Lsave10, .Lsave11
	.word	.Lsave12, .Lsave13, .Lsave14, .Lsave15
.Lrestjt:
	.word	.Lrest0, .Lrest0, .Lrest2, .Lrest2
	.word	.Lrest4, .Lrest4, .Lrest6, .Lrest6
	.word	.Lrest8, .Lrest8, .Lrest10, .Lrest10
	.word	.Lrest12, .Lrest12, .Lrest14, .Lrest14


/* ------------------------------------------------------------------ */
/*
 * int wbt_tramp(void *fn, void *arg)
 *
 * Trampolim do AUTOTESTE (wifi/blocktest.c): windowed -> call0 -> volta.
 * Existe para o teste exercitar exatamente o caminho do blob (entry/call8
 * -> implementacao call0 -> bloqueio -> retw).
 */
	.globl	wbt_tramp
	.type	wbt_tramp, @function
	.align	4
wbt_tramp:
	entry	a1, 16
	mov	a12, a0		/* retorno windowed */
	mov	a14, a2		/* fn  (a2 do chamado = a10 do chamador) */
	mov	a2, a3		/* arg -> a2 (call0) */
	callx0	a14
	mov	a0, a12
	retw.n
	.size	wbt_tramp, . - wbt_tramp

/* ------------------------------------------------------------------ */
/* Salva a janela \k (a0..a15) em regs[k].  So' clobbera a15 (guardado em
 * EXCSAVE6 antes).  Chamado com EXCM=0 e INTLEVEL=15. */
	.macro	SAVEK k
	wsr	a15, excsave6
	rsr	a15, excsave4
	addi	a15, a15, 4*\k
	l32i	a15, a15, 0
	s32i	a0, a15, 0
	s32i	a1, a15, 4
	s32i	a2, a15, 8
	s32i	a3, a15, 12
	s32i	a4, a15, 16
	s32i	a5, a15, 20
	s32i	a6, a15, 24
	s32i	a7, a15, 28
	s32i	a8, a15, 32
	s32i	a9, a15, 36
	s32i	a10, a15, 40
	s32i	a11, a15, 44
	s32i	a12, a15, 48
	s32i	a13, a15, 52
	s32i	a14, a15, 56
	rsr	a14, excsave6
	s32i	a14, a15, 60
	.endm

/*
 * void wifi_win_block(Wsave *s)
 *
 * a2 = s (call0).  Salva as janelas 0..wb (de cima para baixo, terminando
 * em WINDOWBASE=0), troca para a pilha privada e chama s->fn(s) em call0.
 * Quando o processo for acordado, restaura tudo e retorna para o chamador
 * (a implementacao call0 da vtable).
 */
	.globl	wifi_win_block
	.type	wifi_win_block, @function
	.align	4
wifi_win_block:
	wsr	a2, excsave4		/* s */
	rsil	a3, 15			/* PS antigo; interrupcoes desligadas */
	/* PS.WOE=0 durante o salvamento: o SAVEK da janela k usa a8..a15,
	 * que alcancam a janela k+2, ainda marcada viva -- com WOE=1 isso
	 * dispara um WindowOverflow que derrama a janela k+2 na tabela e
	 * nunca e' desempilhado (4 entradas por bloqueio, fault 0x40 com
	 * a tabela cheia: rodada 7 no Sticky e o "nivel 64" do QEMU). */
	rsr	a4, ps
	movi	a5, 1
	slli	a5, a5, 18		/* PS.WOE */
	or	a4, a4, a5
	xor	a4, a4, a5
	wsr	a4, ps
	rsync
	rsr	a2, excsave4
	s32i	a3, a2, 72		/* s->ps */
	rsr	a3, windowbase
	s32i	a3, a2, 64		/* s->wb */
	/* Marca 0..wb como vivas ANTES do laco de derrame (ver §87.2). */
	l32i	a4, a2, 68		/* mask */
	wsr	a4, windowstart
	l32r	a4, .Lsavejt_p
	addx4	a3, a3, a4
	l32i	a3, a3, 0
	jx	a3

/* salva de W para 0; cada bloco cai no de baixo (k-2) */
	.align	4
.Lsave15:
	SAVEK	15
	movi	a15, 13
	wsr	a15, windowbase
	rsync
	j	.Lsave13
	.align	4
.Lsave14:
	SAVEK	14
	movi	a15, 12
	wsr	a15, windowbase
	rsync
	j	.Lsave12
	.align	4
.Lsave13:
	SAVEK	13
	movi	a15, 11
	wsr	a15, windowbase
	rsync
	j	.Lsave11
	.align	4
.Lsave12:
	SAVEK	12
	movi	a15, 10
	wsr	a15, windowbase
	rsync
	j	.Lsave10
	.align	4
.Lsave11:
	SAVEK	11
	movi	a15, 9
	wsr	a15, windowbase
	rsync
	j	.Lsave9
	.align	4
.Lsave10:
	SAVEK	10
	movi	a15, 8
	wsr	a15, windowbase
	rsync
	j	.Lsave8
	.align	4
.Lsave9:
	SAVEK	9
	movi	a15, 7
	wsr	a15, windowbase
	rsync
	j	.Lsave7
	.align	4
.Lsave8:
	SAVEK	8
	movi	a15, 6
	wsr	a15, windowbase
	rsync
	j	.Lsave6
	.align	4
.Lsave7:
	SAVEK	7
	movi	a15, 5
	wsr	a15, windowbase
	rsync
	j	.Lsave5
	.align	4
.Lsave6:
	SAVEK	6
	movi	a15, 4
	wsr	a15, windowbase
	rsync
	j	.Lsave4
	.align	4
.Lsave5:
	SAVEK	5
	movi	a15, 3
	wsr	a15, windowbase
	rsync
	j	.Lsave3
	.align	4
.Lsave4:
	SAVEK	4
	movi	a15, 2
	wsr	a15, windowbase
	rsync
	j	.Lsave2
	.align	4
.Lsave3:
	SAVEK	3
	movi	a15, 1
	wsr	a15, windowbase
	rsync
	j	.Lsave1
	.align	4
.Lsave2:
	SAVEK	2
	movi	a15, 0
	wsr	a15, windowbase
	rsync
	j	.Lsave0
	.align	4
.Lsave1:
	SAVEK	1
	movi	a15, 0
	wsr	a15, windowbase
	rsync
	j	.Lsave0
	.align	4
.Lsave0:
	SAVEK	0
	/* cai no switch */

/* ---- troca para WINDOWBASE=0, pilha privada, chama o helper -------- */
.Lswitch:
	/* as janelas 2..wb ficam guardadas em memoria: marca so' a 0 como
	 * viva, senao a proxima chamada windowed de OUTRO processo estoura
	 * para dentro delas e empilha derrames que nunca seriam desempilhados
	 * (a pilha LIFO do §69.4 e' global). */
	movi	a15, 1
	wsr	a15, windowstart
	movi	a15, 0
	wsr	a15, windowbase
	rsync
	/* de volta a WOE=1 para o helper (o resto do kernel e os outros
	 * processos rodam com overflow ligado) */
	rsr	a15, ps
	movi	a2, 1
	slli	a2, a2, 18
	or	a15, a15, a2
	wsr	a15, ps
	rsync
	rsr	a2, excsave4
	l32i	a1, a2, 80		/* s->ssp */
	s32i	a2, a1, 0		/* o helper pode bloquear; s fica na pilha */
	l32i	a3, a2, 84		/* s->fn */
	callx0	a3
	/* acordou: interrupcoes de novo desligadas para restaurar */
	rsil	a2, 15
	/* WOE=0 de novo para restaurar (o RESTK usa a8..a15 com a janela
	 * k+2 ja' marcada viva); o FINK devolve o PS salvo, com WOE=1 */
	rsr	a3, ps
	movi	a4, 1
	slli	a4, a4, 18
	or	a3, a3, a4
	xor	a3, a3, a4
	wsr	a3, ps
	rsync
	l32i	a2, a1, 0		/* s */
	wsr	a2, excsave4
	/* Marca TODAS as janelas 0..wb como vivas ANTES de mexer no
	 * WINDOWBASE: ir para uma janela cujo bit esta' limpo e' tratado
	 * como underflow pelo hardware. */
	l32i	a3, a2, 68		/* mask */
	wsr	a3, windowstart
	/* A restauracao SEMPRE comeca na janela 0 e sobe de 2 em 2 ate'
	 * wb: cada bloco restaura a janela k e passa para k+2, e o bloco
	 * final (k == wb) restaura a janela toda e faz o ret. */
	j	.Lrest0

/* ------------------------------------------------------------------ */
/* Restauracao.  Bloco k (k < wb): restaura a0..a7 da janela k e sobe
 * para k+2.  Janela 0: restaura a0,a1,a12..a15 (kernel call0).  Bloco
 * final (k == wb): restaura a janela inteira, WINDOWSTART e PS, e ret.
 * So' usa a8..a15 (mortos nessas janelas). */
	.macro	RESTK k, nxt
	.align	4
.Lrest\k:
	rsr	a8, excsave4
	l32i	a9, a8, 64
	movi	a10, \k
	beq	a9, a10, .Lfin\k
	addi	a8, a8, 4*\k
	l32i	a14, a8, 0
	l32i	a0, a14, 0
	l32i	a1, a14, 4
	l32i	a2, a14, 8
	l32i	a3, a14, 12
	l32i	a4, a14, 16
	l32i	a5, a14, 20
	l32i	a6, a14, 24
	l32i	a7, a14, 28
	movi	a8, \k+2
	wsr	a8, windowbase
	rsync
	j	.Lrest\nxt
	.endm

/*
 * Janela 0: o kernel e' call0 -- a12..a15 sao callee-saved e a4 e' o
 * `save` do psram_romcall (escrito a mao; ele usa a4 DEPOIS do callx8,
 * contando com o isolamento da janela).  a2 e' morto depois do callx8
 * (`mov a2, a10`), entao serve de rascunho para trocar o WINDOWBASE.
 */
	.align	4
.Lrest0:
	rsr	a8, excsave4
	l32i	a9, a8, 64
	beqz	a9, .Lfin0
	l32i	a14, a8, 0
	l32i	a0, a14, 0
	l32i	a1, a14, 4
	l32i	a4, a14, 16
	l32i	a12, a14, 48
	l32i	a13, a14, 52
	l32i	a15, a14, 60
	l32i	a14, a14, 56
	movi	a2, 2
	wsr	a2, windowbase
	rsync
	j	.Lrest2

	RESTK	2, 4
	RESTK	4, 6
	RESTK	6, 8
	RESTK	8, 10
	RESTK	10, 12
	RESTK	12, 14
	RESTK	14, 16
/* inalcancavel: wb<=14 e o bloco 14 ja' desvia para .Lfin14 */
.Lrest16:
	j	.Lrest0

/* blocos finais: restauram a janela wb inteira e voltam */
	.macro	FINK k
	.align	4
.Lfin\k:
	l32i	a9, a8, 68		/* mask */
	wsr	a9, windowstart
	addi	a8, a8, 4*\k
	l32i	a14, a8, 0
	l32i	a0, a14, 0
	l32i	a1, a14, 4
	l32i	a2, a14, 8
	l32i	a3, a14, 12
	l32i	a4, a14, 16
	l32i	a5, a14, 20
	l32i	a6, a14, 24
	l32i	a7, a14, 28
	l32i	a8, a14, 32
	l32i	a9, a14, 36
	l32i	a10, a14, 40
	l32i	a11, a14, 44
	l32i	a12, a14, 48
	l32i	a13, a14, 52
	l32i	a15, a14, 60
	l32i	a14, a14, 56
	rsr	a8, excsave4
	l32i	a8, a8, 72		/* ps */
	wsr	a8, ps
	rsync
	ret
	.endm

	FINK	0
	FINK	2
	FINK	4
	FINK	6
	FINK	8
	FINK	10
	FINK	12
	FINK	14

/* ------------------------------------------------------------------ */
	.size	wifi_win_block, . - wifi_win_block


/* ------------------------------------------------------------------ */
/*
 * void wifi_trace_slot(void) -- chamado por CADA trampolim da vtable
 * quando o build tem WIFITRACE (ver wifi/gen.py).  So' age no contexto de
 * boot (`up == nil`), que e' onde o init/start rodam.
 *
 * Salva a2..a7 (os argumentos do slot, que o traco nao pode estragar),
 * chama o C com (slot, ra do blob) -- a12 e' o retorno do blob guardado
 * pelo trampolim -- e restaura.  a12..a15 sao callee-saved no call0, o
 * resto e' rascunho.
 */
	.section .text.wifitrace, "ax"
	.align	4
	.globl	wifi_trace_slot
	.type	wifi_trace_slot, @function
wifi_trace_slot:			/* entrada do slot */
	movi	a15, 0
	j	.Ltrbody
	.globl	wifi_trace_slot_out
	.type	wifi_trace_slot_out, @function
	.align	4
wifi_trace_slot_out:			/* saida do slot */
	movi	a15, 1
.Ltrbody:
	addi	a1, a1, -16
	s32i	a0, a1, 0		/* o callx0 do emissor clobbera a0 */
	l32r	a13, .Ltrsave_p
	s32i	a2, a13, 0
	s32i	a3, a13, 4
	s32i	a4, a13, 8
	s32i	a5, a13, 12
	s32i	a6, a13, 16
	s32i	a7, a13, 20
	l32r	a2, .Ltrslot_p
	l32i	a2, a2, 0
	mov	a3, a12
	mov	a4, a15
	l32r	a14, .Ltrprint_p
	callx0	a14
	l32r	a13, .Ltrsave_p
	l32i	a2, a13, 0
	l32i	a3, a13, 4
	l32i	a4, a13, 8
	l32i	a5, a13, 12
	l32i	a6, a13, 16
	l32i	a7, a13, 20
	l32i	a0, a1, 0
	addi	a1, a1, 16
	ret
	.size	wifi_trace_slot_out, . - wifi_trace_slot
