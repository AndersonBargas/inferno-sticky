/*
 * ESP32-S3 startup and process context primitives (call0 ABI).
 *
 * Entrado pelo bootloader da IDF com UART0 a 115200 8N1.  Nao ha MMU de
 * memoria virtual: todo endereco e' fisico.  O que mapeia flash/PSRAM e' o
 * MMU *do cache* (tabela de 64 KB), e e' dele que o bootloader cuida.
 *
 * _startup roda da IRAM (0x40378000, secao .iram.text), NAO do IROM.
 * Isso e' obrigatorio no S3: o bootloader so' executa da IRAM, nunca
 * configura o cache de instrucoes para o app, e o primeiro fetch de
 * 0x42000020 volta zero (`ill`, EXCCAUSE=0) se o app nao fizer o que o
 * `call_start_cpu0` da IDF faz.  A sequencia aqui e' a mesma da IDF:
 *
 *   rom_config_instruction_cache_mode(16|32 KB, 8 vias, 32 B)
 *   Cache_Suspend_DCache(); rom_config_data_cache_mode(32|64 KB, 8, 32|64)
 *   Cache_Resume_DCache(0)
 *
 * so' entao `call0 main` (esse sim no IROM).  Os enderecos das funcoes
 * da ROM vem de esp32s3.rom.ld.
 *
 * O entry do ELF/imagem e' o primeiro byte desta secao (0x40378000).
 */

#define	IRAM_START	0x40378000

	.section .iram.text, "ax"
	.align	4
	.globl	_startup
	.type	_startup, @function
_startup:
	j	.Lstart			/* 1a instrucao da imagem */
	.align	4
.Lstack:	.word	_stack_top
.Lbss0:		.word	_bss_start
.Lbss1:		.word	_bss_end
.Licfg:		.word	0x40001a1c	/* rom_config_instruction_cache_mode */
.Ldcfg:		.word	0x40001a28	/* rom_config_data_cache_mode */
.Ldsus:		.word	0x400018b4	/* rom_Cache_Suspend_DCache */
.Ldres:		.word	0x400018c0	/* Cache_Resume_DCache */
/* cache geometry: absolute symbols from the Makefile (-Wl,--defsym, see
 * CACHEBIG).  CACHEBIG=1: I 32 KB/8/32 B, D 64 KB/8/64 B (the SRAM for
 * both is already outside the image: IRAM starts at 0x40378000 and the
 * pool stops at 0x3FCF0000).  CACHEBIG=0: the old 16 KB/32 KB, 32 B. */
.Licsz:		.word	_icache_size
.Licway:	.word	_icache_ways
.Licline:	.word	_icache_line
.Ldcsz:		.word	_dcache_size
.Ldcway:	.word	_dcache_ways
.Ldcline:	.word	_dcache_line
	.align	4
.Lstart:
	l32r	a1, .Lstack		/* kernel stack */

	/* Nada de interrupcao antes do kernel estar de pe: o main so'
	 * desmascara quando o primeiro processo entra (kproctramp). */
	rsil	a2, 15

	/* PS.WOE (bit 18) = 1: sem isso um WindowOverflow (call8 aninhado
	 * em codigo windowed -- as chamadas a ROM/PSRAM) vira double
	 * exception em vez de passar pelos handlers de window do trap.S.
	 * A ROM normalmente ja' entrega WOE=1, mas o kernel chama codigo
	 * windowed desde o init da PSRAM; forcar aqui tira a dependencia do
	 * que o bootloader deixou (o valor observado sai em `ps:' no boot). */
	rsr	a2, ps
	movi	a3, 1
	slli	a3, a3, 18
	or	a2, a2, a3
	wsr	a2, ps
	rsync

	/* Marca inicial no UART0 (FIFO em 0x60000000, ja' configurado pelo
	 * bootloader) e no USB-Serial/JTAG (0x60038000), o console
	 * secundario do bootloader da IDF.  Os bytes vao por `movi` e NAO
	 * por leitura de string na IRAM: a janela 0x4037xxxx e' so' de
	 * instrucao -- um l8ui de 0x40378xxx da' LoadStoreError (o l32r
	 * funciona porque usa o caminho de instrucao).
	 */
	movi	a3, 6
	slli	a3, a3, 28		/* a3 = 0x60000000 */
	movi	a6, 0x38
	slli	a6, a6, 12		/* a6 = 0x38000 */
	add	a6, a3, a6		/* a6 = 0x60038000 */
	movi	a5, 0x0d
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x0a
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x5b
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x65
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x73
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x70
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x33
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x32
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x73
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x33
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x5d
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x20
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x5f
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x73
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x74
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x61
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x72
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x74
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x75
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x70
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x20
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x28
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x69
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x72
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x61
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x6d
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x29
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x0d
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */
	movi	a5, 0x0a
	s8i	a5, a3, 0		/* UART0 */
	s8i	a5, a6, 0		/* USB EP1 */
	movi	a8, 1
	s32i	a8, a6, 4		/* USB WR_DONE */

	/* ---- cache init (o que o bootloader nao faz) ----
	 *
	 * O bootloader da IDF so' executa da IRAM: liga o bit de enable do
	 * cache, mas nunca chama rom_config_instruction_cache_mode, que e'
	 * quem aloca a SRAM do cache, ajusta modo/tamanho e invalida.  Sem
	 * isso o primeiro fetch de 0x42000020 volta zero (`ill`, EXCCAUSE=0).
	 * E' o que o call_start_cpu0 da IDF faz no inicio do app.
	 *
	 * As funcoes da ROM usam a ABI windowed (entry/retw), entao tem que
	 * ser callx8 -- com callx0 o retw.n delas da' IllegalInstruction.
	 */
2:	l32r	a2, .Licfg
	l32r	a3, .Licsz		/* I-cache: tamanho (CACHEBIG) */
	l32r	a4, .Licway		/* vias */
	l32r	a5, .Licline		/* linha */
	mov	a9, a2
	callx8	a9

	l32r	a2, .Ldsus
	mov	a9, a2
	callx8	a9

	l32r	a2, .Ldcfg
	l32r	a3, .Ldcsz		/* D-cache: tamanho (CACHEBIG) */
	l32r	a4, .Ldcway
	l32r	a5, .Ldcline
	mov	a9, a2
	callx8	a9

	movi	a2, 0
	l32r	a3, .Ldres
	mov	a9, a3
	callx8	a9

	/* marca 'C' no UART0: o init de cache completou */
	movi	a3, 6
	slli	a3, a3, 28
	movi	a5, 0x43
	s8i	a5, a3, 0

	/* zero .bss (the image only loads .data) */
6:	l32r	a2, .Lbss0
	l32r	a3, .Lbss1
	movi	a4, 0
3:	bgeu	a2, a3, 4f
	s32i	a4, a2, 0
	addi	a2, a2, 4
	j	3b

4:	call0	main
5:	j	5b
	.size	_startup, . - _startup

/*
 * int setlabel(Label *l)  -- returns 0 the first time
 */
	.globl	setlabel
	.type	setlabel, @function
	.align	4
setlabel:
	s32i	a1, a2, 0		/* l->sp */
	s32i	a0, a2, 4		/* l->pc (return address) */
	s32i	a12, a2, 8
	s32i	a13, a2, 12
	s32i	a14, a2, 16
	s32i	a15, a2, 20
	movi	a2, 0
	ret
	.size	setlabel, . - setlabel

/*
 * void gotolabel(Label *l) -- "returns" 1 from the matching setlabel
 */
	.globl	gotolabel
	.type	gotolabel, @function
	.align	4
gotolabel:
	mov	a3, a2
	l32i	a1, a3, 0
	l32i	a0, a3, 4
	l32i	a12, a3, 8
	l32i	a13, a3, 12
	l32i	a14, a3, 16
	l32i	a15, a3, 20
	movi	a2, 1
	ret
	.size	gotolabel, . - gotolabel

/*
 * Interrupt masking.  rsil returns the old PS in a2, which is what the
 * kernel stores and later hands back to splx.
 */
	.globl	splhi
	.type	splhi, @function
	.align	4
splhi:
	rsil	a2, 15
	ret
	.size	splhi, . - splhi

	.globl	spllo
	.type	spllo, @function
	.align	4
spllo:
	rsil	a2, 0
	ret
	.size	spllo, . - spllo

	.globl	splx
	.type	splx, @function
	.align	4
splx:
	wsr	a2, ps
	rsync
	ret
	.size	splx, . - splx

	.globl	splxpc
	.type	splxpc, @function
	.align	4
splxpc:
	wsr	a2, ps
	rsync
	ret
	.size	splxpc, . - splxpc

/*
 * int islo(void) -- non-zero if interrupts are enabled
 */
	.globl	islo
	.type	islo, @function
	.align	4
islo:
	rsr	a2, ps
	extui	a2, a2, 0, 4
	beqz	a2, 1f
	movi	a2, 0
	ret
1:	movi	a2, 1
	ret
	.size	islo, . - islo

/*
 * int _tas(Lock *l) -- 0 if acquired, 1 if already locked
 */
	.globl	_tas
	.type	_tas, @function
	.align	4
_tas:
	movi	a3, 0
	wsr	a3, scompare1
	movi	a4, 1
	memw
	s32c1i	a4, a2, 0
	memw
	mov	a2, a4
	ret
	.size	_tas, . - _tas

/*
 * void gotopc(ulong pc)
 */
	.globl	gotopc
	.type	gotopc, @function
	.align	4
gotopc:
	jx	a2
	.size	gotopc, . - gotopc

/*
 * Primeira entrada de um processo de kernel criado por kprocchild.
 * A pilha preparada em C tem: [0]=func, [1]=arg.
 */
	.globl	kproctramp
	.type	kproctramp, @function
	.align	4
kproctramp:
	l32i	a3, a1, 0		/* func */
	l32i	a2, a1, 4		/* arg */
	addi	a1, a1, 16
	/*
	 * Normalize WINDOWBASE=0 (WiFi Phase C, docs/port-plan.md §87).
	 *
	 * WINDOWBASE is a core-global register: a new process inherited the
	 * base of whoever scheduled it (the boot ends at base 9 because of
	 * the ROM/PSRAM windowed calls).  call0 code does not care about the
	 * base, but the blob's window chain is [base, base+2, ...] and the
	 * ppTask blocking (wifi/wblock.S) saves/restores "the live windows
	 * 0..W".  Zeroing it here means every kernel process runs call0 at
	 * window 0 and the blob chain always starts at 0 -> 2 -> 4.
	 */
	mov	a4, a1
	wsr	a4, excsave5
	mov	a4, a2
	wsr	a4, excsave6
	mov	a4, a3
	wsr	a4, excsave7
	movi	a4, 0
	wsr	a4, windowbase
	movi	a5, 0
	wsr	a5, windowstart
	rsync
	rsr	a1, excsave5
	rsr	a2, excsave6
	rsr	a3, excsave7
	/* gotolabel() nao restaura PS: um processo novo nasce com o PS do
	 * contexto que o escalonou (o sched() vem de splhi, INTLEVEL=15).
	 * rsil 0 zera s'o' o INTLEVEL, preservando WOE/UM/EXCM. */
	rsil	a4, 0
	callx0	a3
	/*
	 * A kproc function MUST NOT return.  The old `j 1b' here spun the
	 * CPU forever with interrupts enabled but without preemption: the
	 * console stopped, nothing else ran and the machine looked hung
	 * (one of the faces of the "4 minutes" symptom).  Park it and say
	 * who returned: a stuck kproc is a bug to fix, not a system hang.
	 * a2 = func: the pointer is still in the 16-byte frame kproctramp
	 * popped at entry, and a1 points just above it.
	 */
	l32i	a2, a1, -16
	call0	kprocreturn
1:	j	1b
	.size	kproctramp, . - kproctramp

/*
 * void psram_romcall(void *fn, ulong *args, ulong *save)
 *
 * Chama uma funcao da ROM (ABI windowed) a partir do kernel call0.
 *
 * Como a janela funciona (Xtensa ABI):
 *
 *   - CALL8 nao gira a janela: ele poe a rotacao em PS.CALLINC e nos
 *     dois bits altos do endereco de retorno;
 *   - ENTRY (prologo do chamado) e' quem gira: WINDOWBASE += CALLINC e,
 *     ao mesmo tempo, COPIA O a1 (SP) do chamador para o a1 do chamado,
 *     subtraindo o tamanho do quadro.
 *
 * Ou seja: o chamado usa a NOSSA pilha (a1), nao o a9.  Os argumentos
 * 7..13 ficam em [a1+0..24] do chamador -- por isso esta rotina abre um
 * quadro de 48 bytes e escreve os argumentos de pilha ali (o quadro do
 * chamado comeca abaixo do nosso a1 e nao os toca).
 *
 * Os 6 primeiros argumentos vao em a10..a15 (= a2..a7 do chamado, que
 * e' a metade alta da nossa janela).  a0..a7 nao sao tocados pelo
 * chamado, mas a12..a15 sao callee-saved no call0 e caem justamente na
 * janela do chamado -- salvamos em save[0..3].
 */
	.section .text.psram_romcall, "ax"
	.align	4
	.globl	psram_romcall
	.type	psram_romcall, @function
psram_romcall:
	addi	a1, a1, -48
	s32i	a12, a4, 0
	s32i	a13, a4, 4
	s32i	a14, a4, 8
	s32i	a15, a4, 12
	l32i	a6, a3, 24
	s32i	a6, a1, 0
	l32i	a6, a3, 28
	s32i	a6, a1, 4
	l32i	a6, a3, 32
	s32i	a6, a1, 8
	l32i	a6, a3, 36
	s32i	a6, a1, 12
	l32i	a6, a3, 40
	s32i	a6, a1, 16
	l32i	a6, a3, 44
	s32i	a6, a1, 20
	l32i	a6, a3, 48
	s32i	a6, a1, 24
	l32i	a10, a3, 0
	l32i	a11, a3, 4
	l32i	a12, a3, 8
	l32i	a13, a3, 12
	l32i	a14, a3, 16
	l32i	a15, a3, 20
	/*
	 * A janela do chamador (call0) TEM que estar marcada como viva no
	 * WINDOWSTART antes do callx8.  Numa ABI toda windowed isso e' o
	 * `entry` do chamador que garante; o kernel e' call0 e nunca passou
	 * por um `entry`, entao o bit da janela atual pode estar 0 -- e aí
	 * o `retw` do calado levanta WindowUnderflow para uma janela que
	 * nunca foi derramada (nao ha spill slot nenhum para restaurar).
	 * Foi o fault de `nivel 64` do primeiro WINTEST=2 com a tabela de
	 * derrame (fill com SP que nunca foi spillado).
	 */
	/*
	 * With interrupts off: the MAC interrupt calls the blob too, and on
	 * a deep chain it spills this process's older windows, clearing their
	 * WINDOWSTART bits.  An interrupt between the rsr and the wsr had
	 * those bits set again from the old value, so the hardware took
	 * windows that were in the spill table for live ones (code-64 fault
	 * in the wifi process, during a long download).
	 */
	rsil	a5, 15
	rsr	a6, windowbase
	movi	a7, 1
	ssl	a6
	sll	a7, a7
	rsr	a6, windowstart
	or	a6, a6, a7
	wsr	a6, windowstart
	rsync
	wsr	a5, ps
	rsync
	callx8	a2
	mov	a2, a10
	l32i	a12, a4, 0
	l32i	a13, a4, 4
	l32i	a14, a4, 8
	l32i	a15, a4, 12
	addi	a1, a1, 48
	ret
	.size	psram_romcall, . - psram_romcall

/*
 * int flashwr_safe(void *fn, ulong *args, ulong *save, void *dstack)
 *
 * Chama um comando de flash (esp_rom_opiflash_exec_cmd) do jeito que a
 * IDF exige: com os caches de instrucao e de dados SUSPENSOS e rodando
 * de IRAM/DRAM.  Explicacao (round 81 do BUGFIX):
 *
 *   - a flash e a PSRAM dividem o barramento MSPI; com o cache ligado,
 *     uma linha de PSRAM (a pilha do kproc!) pode ser buscada no meio de
 *     um page program e truncar o comando -> o CMD do SPI1 nunca zera e
 *     o boot para dentro do laco da ROM (foi o sintoma no silicio);
 *   - a sequencia e' a da IDF (`spi_flash_disable_interrupts_caches...`
 *     + `esp_cache_suspend_ext_mem_cache`): suspende ICache, suspende
 *     DCache, roda o comando, resume ICache, resume DCache;
 *   - durante o comando NAO se pode tocar em PSRAM (pilha e buffers tem
 *     que ser DRAM) nem executar codigo do IROM: por isso esta rotina e
 *     o `callrom' abaixo moram em .iram.flash e a pilha e' a `safestack'
 *     estatica em .bss (DRAM) que o C passa em dstack.
 *
 * `save' nao e' usado (a janela e' salva na pilha de DRAM); existe para
 * manter a assinatura do psram_romcall.  Marcadores crus no USB/UART:
 * `<` inicio, `1' ICache suspenso, `2' DCache suspenso, `3' comando
 * voltou, `6' indo para o poll do WIP, `4' WIP baixou, `5' estourou o
 * teto do poll (and bumps flashwipstall, which flashwr.c turns into the
 * `timeout: flashwip ...' line), `>` caches resumidos.  Se o console parar
 * em `<1' o problema e' o suspend do ICache; em `<12' o do DCache; sem `3'
 * o comando SPI1; entre `6' e `4'/`5' o poll pelo SPI_MEM.
 *
 * Round 85 (BUGFIX do round 84 que faltava nesta arvore): a ROM volta do
 * PP/SE ANTES de o chip terminar.  Com os caches suspensos, uma SEGUNDA
 * chamada a ROM (o RDSR do poll) nunca voltava no silicio -> o aparelho
 * travava dentro de `<1236'.  O poll agora e' feito pelos registradores
 * do SPI_MEM (comando de usuario), sem ROM nenhuma:
 *
 *   1. salva SPI_MEM_CTRL e SPI_MEM_MISC; CTRL=0 (cmd/miso em 1 linha) e
 *      MISC com CS0_DIS=0/CS_KEEP_ACTIVE=0 (o motor dirige o CS0);
 *   2. USER = USR_COMMAND|USR_MISO, USER2 = 0x05|(7<<28) (RDSR de 8
 *      bits), MISO_DLEN = 7;
 *   3. zera W0, liga CMD.USR e espera o bit baixar (o comando leva ~8
 *      ciclos de SPI);
 *   4. le' W0: o bit 0 de QUALQUER um dos 4 bytes diz "ocupado" (W0 foi
 *      zerado antes; ler so' o byte baixo poderia dar 0 e resumir o cache
 *      com o chip ainda programando);
 *   5. WIP=1: respira ~100 ciclos e repete, ate' 400.000 RDSR (~0,5 s
 *      com a respiracao, cobre o SE de 50-400 ms); WIP=0: `4'; teto: `5';
 *   6. restaura CTRL e MISC.  Tudo em IRAM/DRAM, nada de ROM.
 */
	.section .iram.flash, "ax"
	.align 4
.Lflashlit:
.Llit_csi:	.word	0x4004f3a0	/* Cache_Suspend_ICache */
.Llit_csd:	.word	0x4004f42c	/* Cache_Suspend_DCache */
.Llit_cri:	.word	0x4004f3f4	/* Cache_Resume_ICache */
.Llit_crd:	.word	0x4004f480	/* Cache_Resume_DCache */
.Llit_uart:	.word	0x60000000	/* UART0 */
.Llit_usbep:	.word	0x60038000	/* USB-Serial/JTAG EP1 */
.Llit_usbconf:	.word	0x60038004
.Llit_dummy:	.word	.Ldummy
.Llit_csave:	.word	.Lcachesave
/* SPI1 (SPI_MEM): o motor de comandos do flash -- ver o poll do WIP */
.Llit_spi1:	.word	0x60002000
.Llit_usr:	.word	0x90000000	/* USR_COMMAND|USR_MISO */
.Llit_usr2:	.word	0x70000005	/* RDSR 0x05 de 8 bits */
.Llit_usrbit:	.word	0x00040000	/* CMD.USR */
.Llit_wip:	.word	0x01010101	/* LSB de cada byte de W0 */
.Llit_miscmask:	.word	0xfffffbfe	/* CS0_DIS=0, CS_KEEP_ACTIVE=0 */
/* .bss counter (DRAM): flashwr.c turns it into the `timeout:' line */
.Llit_wipstall:	.word	flashwipstall
/* .bss flag (DRAM): 0 = no markers (flashwr.c, the OTA writes) */
.Llit_rawmarks:	.word	flashmarks

	.globl	flashwr_safe
	.type	flashwr_safe, @function
	.align	4
flashwr_safe:
	/* a2=fn, a3=args, a4=save, a5=dstack_top */
	mov	a15, a1
	mov	a1, a5
	addi	a1, a1, -64		/* 16-byte aligned (64) */
	s32i	a0, a1, 0
	s32i	a12, a1, 4
	s32i	a13, a1, 8
	s32i	a14, a1, 12
	s32i	a15, a1, 16
	s32i	a2, a1, 20		/* fn */
	s32i	a3, a1, 24		/* args */
	s32i	a4, a1, 28		/* save (nao usado) */

	movi	a2, 0x3c		/* '<' */
	call0	.Lrawputc

	l32r	a2, .Llit_csi
	l32r	a3, .Llit_dummy
	l32r	a4, .Llit_csave
	call0	.Lcallrom
	s32i	a2, a1, 32		/* autoload do ICache */
	movi	a2, 0x31		/* '1' */
	call0	.Lrawputc

	l32r	a2, .Llit_csd
	l32r	a3, .Llit_dummy
	l32r	a4, .Llit_csave
	call0	.Lcallrom
	s32i	a2, a1, 36		/* autoload do DCache */
	movi	a2, 0x32		/* '2' */
	call0	.Lrawputc

	l32i	a2, a1, 20
	l32i	a3, a1, 24
	l32i	a4, a1, 28
	call0	.Lcallrom
	movi	a2, 0x33		/* '3' */
	call0	.Lrawputc

	/*
	 * Poll do WIP pelo motor de comando do SPI_MEM (round 85).  A ROM
	 * volta antes do PP/SE terminar e chamar a ROM de novo com os
	 * caches suspensos travava o silicio (round 84, `<1236').  Aqui
	 * nada de ROM: registradores, tudo em IRAM/DRAM.
	 */
	movi	a2, 0x36		/* '6': indo para o RDSR */
	call0	.Lrawputc

	l32r	a14, .Llit_spi1
	l32i	a6, a14, 0x08		/* SPI_MEM_CTRL */
	s32i	a6, a1, 40		/* salva */
	l32i	a6, a14, 0x34		/* SPI_MEM_MISC */
	s32i	a6, a1, 44		/* salva */
	movi	a6, 0
	s32i	a6, a14, 0x08		/* CTRL=0: cmd e miso em 1 linha */
	l32i	a7, a14, 0x34
	l32r	a8, .Llit_miscmask
	and	a7, a7, a8
	s32i	a7, a14, 0x34		/* CS0 ativo (o motor dirige) */
	l32r	a6, .Llit_usr
	s32i	a6, a14, 0x18		/* USER: comando + miso */
	l32r	a6, .Llit_usr2
	s32i	a6, a14, 0x20		/* USER2: RDSR 8 bits */
	movi	a6, 7
	s32i	a6, a14, 0x28		/* MISO_DLEN: 8 bits */
	movi	a13, 400000		/* teto (~0,5 s com a respiracao) */
.Lwip_loop:
	movi	a6, 0
	s32i	a6, a14, 0x58		/* W0 = 0 (o chip escreve o status) */
	l32i	a6, a14, 0x00
	l32r	a8, .Llit_usrbit
	or	a6, a6, a8
	s32i	a6, a14, 0x00		/* CMD |= USR */
	movi	a9, 2000
.Lwip_cmdwait:
	l32i	a6, a14, 0x00
	and	a6, a6, a8
	beqz	a6, .Lwip_read		/* comando terminou */
	addi	a9, a9, -1
	bnez	a9, .Lwip_cmdwait
	j	.Lwip_next		/* nao voltou: tenta de novo */
.Lwip_read:
	l32i	a6, a14, 0x58		/* W0: status */
	l32r	a7, .Llit_wip
	and	a6, a6, a7
	beqz	a6, .Lwip_ok		/* WIP=0: o chip terminou */
	movi	a9, 100			/* ainda programa: respira */
.Lwip_spin:
	addi	a9, a9, -1
	bnez	a9, .Lwip_spin
.Lwip_next:
	addi	a13, a13, -1
	bnez	a13, .Lwip_loop
	movi	a2, 0x35		/* '5': estourou o teto */
	call0	.Lrawputc
	l32r	a2, .Llit_wipstall
	l32i	a3, a2, 0
	addi	a3, a3, 1
	s32i	a3, a2, 0		/* flashwipstall++ (flashwr.c loga) */
	j	.Lwip_rest
.Lwip_ok:
	movi	a2, 0x34		/* '4': WIP baixou */
	call0	.Lrawputc
.Lwip_rest:
	l32r	a14, .Llit_spi1
	l32i	a6, a1, 40
	s32i	a6, a14, 0x08		/* restaura CTRL */
	l32i	a6, a1, 44
	s32i	a6, a14, 0x34		/* restaura MISC */

	l32r	a2, .Llit_dummy
	l32i	a6, a1, 32
	s32i	a6, a2, 0
	l32r	a2, .Llit_cri
	l32r	a3, .Llit_dummy
	l32r	a4, .Llit_csave
	call0	.Lcallrom

	l32r	a2, .Llit_dummy
	l32i	a6, a1, 36
	s32i	a6, a2, 0
	l32r	a2, .Llit_crd
	l32r	a3, .Llit_dummy
	l32r	a4, .Llit_csave
	call0	.Lcallrom

	movi	a2, 0x3e		/* '>' */
	call0	.Lrawputc

	l32i	a0, a1, 0
	l32i	a12, a1, 4
	l32i	a13, a1, 8
	l32i	a14, a1, 12
	l32i	a15, a1, 16
	mov	a1, a15
	ret
	.size	flashwr_safe, . - flashwr_safe

/*
 * Chamada windowed a partir de codigo call0, com a janela marcada viva
 * (mesma sequencia do psram_romcall).  Salva a0/a12..a15 na pilha de
 * DRAM; os 7 argumentos de pilha vao em [a1+0..24] e o `entry' do
 * chamado subtrai o quadro dele.
 */
.Lcallrom:
	addi	a1, a1, -112
	s32i	a0, a1, 64
	s32i	a12, a1, 68
	s32i	a13, a1, 72
	s32i	a14, a1, 76
	s32i	a15, a1, 80

	l32i	a6, a3, 24
	s32i	a6, a1, 0
	l32i	a6, a3, 28
	s32i	a6, a1, 4
	l32i	a6, a3, 32
	s32i	a6, a1, 8
	l32i	a6, a3, 36
	s32i	a6, a1, 12
	l32i	a6, a3, 40
	s32i	a6, a1, 16
	l32i	a6, a3, 44
	s32i	a6, a1, 20
	l32i	a6, a3, 48
	s32i	a6, a1, 24

	l32i	a10, a3, 0
	l32i	a11, a3, 4
	l32i	a12, a3, 8
	l32i	a13, a3, 12
	l32i	a14, a3, 16
	l32i	a15, a3, 20

	rsr	a6, windowbase
	movi	a7, 1
	ssl	a6
	sll	a7, a7
	rsr	a6, windowstart
	or	a6, a6, a7
	wsr	a6, windowstart
	rsync
	callx8	a2
	mov	a2, a10

	l32i	a0, a1, 64
	l32i	a12, a1, 68
	l32i	a13, a1, 72
	l32i	a14, a1, 76
	l32i	a15, a1, 80
	addi	a1, a1, 112
	ret

/*
 * ulong sleep_romcall(void *fn, ulong *args)
 *
 * psram_romcall for code that runs with the caches suspended (sleep.c,
 * sleepcore): the same windowed call (.Lcallrom), but from IRAM and with
 * a0 saved on the caller's stack, which there is the DRAM slpstack.
 */
	.globl	sleep_romcall
	.type	sleep_romcall, @function
	.align	4
sleep_romcall:
	addi	a1, a1, -16
	s32i	a0, a1, 0
	call0	.Lcallrom		/* a2 = fn, a3 = args */
	l32i	a0, a1, 0
	addi	a1, a1, 16
	ret
	.size	sleep_romcall, . - sleep_romcall

/*
 * void sleep_onstack(void (*fn)(void*), void *arg, void *top)
 *
 * Call fn(arg) with the stack pointer at top (16-byte aligned), and come
 * back to the caller's stack.  sleep.c runs the light sleep on a DRAM
 * stack because the caller's may be in PSRAM, which the suspended caches
 * cannot reach.  call0 ABI: fn keeps a12..a15.
 */
	.globl	sleep_onstack
	.type	sleep_onstack, @function
	.align	4
sleep_onstack:
	mov	a8, a1
	mov	a1, a4
	addi	a1, a1, -16
	s32i	a0, a1, 0
	s32i	a8, a1, 4
	mov	a8, a2
	mov	a2, a3
	callx0	a8
	l32i	a0, a1, 0
	l32i	a8, a1, 4
	mov	a1, a8
	ret
	.size	sleep_onstack, . - sleep_onstack

/*
 * putchar sem cache: escreve no USB (o console do Sticky) e no UART0.
 * Usa so' registradores (sem pilha), porque roda com a DCache suspensa.
 */
.Lrawputc:
	l32r	a8, .Llit_rawmarks
	l32i	a8, a8, 0
	beqz	a8, .Lrp_none		/* markers off (OTA image writes) */
	l32r	a8, .Llit_usbconf
	movi	a11, 400
.Lrp_usb:
	l32i	a9, a8, 0
	extui	a9, a9, 1, 1		/* SERIAL_IN_EP_DATA_FREE */
	bnez	a9, .Lrp_send
	addi	a11, a11, -1
	bnez	a11, .Lrp_usb
	j	.Lrp_uart
.Lrp_send:
	l32r	a9, .Llit_usbep
	s32i	a2, a9, 0
	movi	a9, 1
	s32i	a9, a8, 0
.Lrp_uart:
	l32r	a8, .Llit_uart
	movi	a11, 100000
	movi	a10, 0x7e
.Lrp_uloop:
	l32i	a9, a8, 0x1c
	extui	a9, a9, 16, 10
	blt	a9, a10, .Lrp_up
	addi	a11, a11, -1
	bnez	a11, .Lrp_uloop
	ret
.Lrp_up:
	s32i	a2, a8, 0
.Lrp_none:
	ret

	.align 4
.Ldummy:
	.zero	52
.Lcachesave:
	.zero	16
