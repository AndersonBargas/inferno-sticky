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
 * a2 = s (call0).  Saves the WHOLE physical register file (64 registers =
 * 16 units of 4) in s->regs, together with WINDOWSTART, WINDOWBASE and PS,
 * switches to WINDOWBASE=0 on the private stack and calls s->fn(s) in
 * call0.  When the process is woken, it puts the register file and
 * WINDOWSTART back exactly as they were and returns to the caller (the
 * call0 vtable implementation).
 *
 * Saving the whole file, rather than "windows 0..wb, every other unit",
 * makes no assumption about the frames: a chain that wrapped (deeper than
 * the 16 units, with windows already spilled to the spill table), call4
 * or call12 frames, an odd WINDOWBASE.  Windows that were spilled stay in
 * the process's own spill table (trap.S) and are filled by the normal
 * underflow when the chain returns, because WINDOWSTART comes back as it
 * was.  The old version forced the windows 0..wb live and restored stale
 * registers over windows that had been spilled -- round 9's code-64 fault
 * (fill with a mismatched WINDOWBASE).
 *
 * All of it runs with INTLEVEL=15 and PS.WOE=0, so ROTW and the loads and
 * stores raise no window exceptions.  Group k = units k..k+3 = a0..a15 at
 * WINDOWBASE=k, stored at s->regs[k] (offset 128 + 64*k); the four groups
 * are k = wb, wb+4, wb+8, wb+12 (mod 16).
 */
	.macro	SAVEG
	wsr	a15, excsave6
	wsr	a14, excsave5
	rsr	a15, windowbase
	slli	a15, a15, 6
	rsr	a14, excsave4
	add	a15, a15, a14
	addi	a15, a15, 127
	addi	a15, a15, 1		/* &s->regs[WINDOWBASE] */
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
	rsr	a14, excsave5
	s32i	a14, a15, 56
	rsr	a14, excsave6
	s32i	a14, a15, 60
	.endm

	.macro	RESTG
	rsr	a15, windowbase
	slli	a15, a15, 6
	rsr	a14, excsave4
	add	a15, a15, a14
	addi	a15, a15, 127
	addi	a15, a15, 1
	l32i	a0, a15, 0
	l32i	a1, a15, 4
	l32i	a2, a15, 8
	l32i	a3, a15, 12
	l32i	a4, a15, 16
	l32i	a5, a15, 20
	l32i	a6, a15, 24
	l32i	a7, a15, 28
	l32i	a8, a15, 32
	l32i	a9, a15, 36
	l32i	a10, a15, 40
	l32i	a11, a15, 44
	l32i	a12, a15, 48
	l32i	a13, a15, 52
	l32i	a14, a15, 56
	l32i	a15, a15, 60
	.endm

	.globl	wifi_win_block
	.type	wifi_win_block, @function
	.align	4
wifi_win_block:
	wsr	a2, excsave4		/* s */
	rsil	a3, 15			/* old PS; interrupts off */
	s32i	a3, a2, 72		/* s->ps (WOE=1) */
	rsr	a4, ps
	movi	a5, 1
	slli	a5, a5, 18		/* PS.WOE */
	or	a4, a4, a5
	xor	a4, a4, a5
	wsr	a4, ps
	rsync
	rsr	a3, windowbase
	s32i	a3, a2, 64		/* s->wb */
	rsr	a3, windowstart
	s32i	a3, a2, 88		/* s->wsorig */
	/* a2..a5 of this call0 frame are dead scratch from here on */
	SAVEG
	rotw	4
	SAVEG
	rotw	4
	SAVEG
	rotw	4
	SAVEG
	rotw	4			/* back at wb */

	/* WINDOWBASE=0, only window 0 live, WOE back on, private stack */
	movi	a15, 1
	wsr	a15, windowstart
	movi	a15, 0
	wsr	a15, windowbase
	rsync
	rsr	a15, ps
	movi	a2, 1
	slli	a2, a2, 18
	or	a15, a15, a2
	wsr	a15, ps
	rsync
	rsr	a2, excsave4
	l32i	a1, a2, 80		/* s->ssp */
	s32i	a2, a1, 0		/* the helper may block; keep s */
	l32i	a3, a2, 84		/* s->fn */
	callx0	a3

	/* woken: interrupts off, WOE off, put everything back */
	rsil	a2, 15
	rsr	a3, ps
	movi	a4, 1
	slli	a4, a4, 18
	or	a3, a3, a4
	xor	a3, a3, a4
	wsr	a3, ps
	rsync
	l32i	a2, a1, 0		/* s */
	wsr	a2, excsave4
	l32i	a3, a2, 64		/* s->wb */
	wsr	a3, windowbase
	rsync
	rotw	4
	RESTG
	rotw	4
	RESTG
	rotw	4
	RESTG
	rotw	4			/* at wb: this group last */
	RESTG
	/* a8 of this call0 frame is dead scratch (caller-saved) */
	rsr	a8, excsave4
	l32i	a8, a8, 88		/* s->wsorig */
	wsr	a8, windowstart
	rsr	a8, excsave4
	l32i	a8, a8, 72		/* s->ps, WOE=1 */
	wsr	a8, ps
	rsync
	ret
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
	/*
	 * a0 and a2..a7 go on the stack, not in a global save area: the
	 * MAC interrupt calls slots too, and with one shared area an ISR
	 * landing between the save and the restore handed the task the
	 * ISR's arguments (round 18: _queue_recv got handle 0x1 and took a
	 * LoadProhibited).
	 */
	addi	a1, a1, -32
	s32i	a0, a1, 0		/* o callx0 do emissor clobbera a0 */
	s32i	a2, a1, 4
	s32i	a3, a1, 8
	s32i	a4, a1, 12
	s32i	a5, a1, 16
	s32i	a6, a1, 20
	s32i	a7, a1, 24
	l32r	a2, .Ltrslot_p
	l32i	a2, a2, 0
	mov	a3, a12
	mov	a4, a15
	l32r	a14, .Ltrprint_p
	callx0	a14
	l32i	a2, a1, 4
	l32i	a3, a1, 8
	l32i	a4, a1, 12
	l32i	a5, a1, 16
	l32i	a6, a1, 20
	l32i	a7, a1, 24
	l32i	a0, a1, 0
	addi	a1, a1, 32
	ret
	.size	wifi_trace_slot_out, . - wifi_trace_slot
