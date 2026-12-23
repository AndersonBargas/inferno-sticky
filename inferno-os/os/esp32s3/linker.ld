/*
 * Layout do kernel do Inferno no ESP32-S3 (imagem de app da IDF).
 *
 * Regras que o bootloader da IDF impoe a uma imagem de app
 * (components/bootloader_support/src/esp_image_format.c):
 *
 *  1. o primeiro segmento da imagem (indice 0) tem que estar no DROM e
 *     comecar com um esp_app_desc_t (magic 0xABCD5432, >= 256 bytes);
 *  2. para todo segmento mapeado, (offset_no_arquivo + 0x10000) % 64K tem
 *     que ser igual a load_addr % 64K -- e' assim que ele mapeia a pagina
 *     de 64 KB do flash na pagina de mesmo indice do vaddr;
 *  3. so' pode existir UM segmento mapeado por pagina de 64 KB (o
 *     elf2image recusa dois; e o bootloader so' mapeia o primeiro DROM e
 *     o primeiro IROM que encontra).
 *
 * Por isso TODO o codigo (startup + vecbase + .text + root FS) vive numa
 * unica secao de saida `.irom`, que o elf2image transforma num unico
 * segmento com load = 0x42000020.  O elf2image posiciona o header desse
 * segmento no offset 0x18 da pagina 1 do arquivo, de modo que os dados
 * caem em 0x10020 e o vaddr correspondente e' 0x42000020 (mesmo layout
 * dos apps da IDF).
 *
 *   DROM 0x3C400020  .rodata com so' o app_desc (0x100 bytes)
 *   IROM 0x42000020  .irom  (startup, vecbase 1 KB, .text)
 *   DRAM 0x3FC88000  .dramro (.rodata + .iromdata), .data, .bss e pilha
 */

ENTRY(_startup)

MEMORY
{
	/* A MMU do cache do S3 e' COMPARTILHADA entre o barramento I e o D:
	 * o indice da entrada e' (vaddr & 0x1FFFFFF) >> 16, entao
	 * 0x3C000000+n e 0x42000000+n caem na MESMA entrada.  Com o DROM em
	 * 0x3C010020 (entrada 1) ele colidia com a segunda pagina do IROM
	 * (0x42010000, entrada 1) -- o bootloader mapeia o DROM e depois o
	 * IROM, que sobrescreve a entrada: era o 'N' do app_desc no QEMU e
	 * no Sticky (ver docs/port-plan.md §50).  Em 0x3C400020 (entrada
	 * 64) o DROM fica livre: IROM usa 0..5, PSRAM 128..255.
	 * LENGTH 4 MB = entradas 64..127.  Hoje so' o app_desc (0x100 B)
	 * mora aqui: o root FS saiu para a particao `rootfs' (janela de
	 * 16 MB nas entradas 256..511, ver flash.c e port-plan §67). */
	drom (r)  : ORIGIN = 0x3C400020, LENGTH = 4M
	/* trampoline de boot na IRAM (D/IRAM visto pelo bus I).  O S3 nao
	 * executa do IROM antes de o app configurar o cache de instrucoes
	 * (o bootloader so' roda da IRAM) -- ver l.s e docs/port-plan.md
	 * §46.  4 KB bastam para startup + pool de literais. */
	/* 4 KB trampoline + .iram.flash + the hot code (.iram.hot, IRAMHOT).
	 * The DRAM window starts right after whatever lands here (see
	 * .dramro below), so the length is only a ceiling. */
	iram (rwx) : ORIGIN = 0x40378000, LENGTH = 128K
	irom (rx) : ORIGIN = 0x42000020, LENGTH = 4M - 0x20
	/* D/IRAM: 0x3FC88000..0x3FCF0000.  Essa janela e' o MESMO silicio
	 * de 0x40378000..0x403E0000 (offset 0x6F0000), entao o comeco fica
	 * reservado para o trampoline acima.  Acima de 0x3FCF0000 esta' o
	 * cache de dados -- escrever la' corrompe o cache (o QEMU nao
	 * reclama, o silicio sim).  A pilha fica nos 16 KB do topo.
	 *
	 * The region starts at the trampoline's alias (0x3FC88000); .dramro
	 * is placed after the D alias of the last IRAM byte, so the IRAM hot
	 * code (IRAMHOT) and the DRAM never overlap. */
	dram (rw) : ORIGIN = 0x3FC88000, LENGTH = 0x67000
}

SECTIONS
{
	/* DROM do app: o app_desc (exigencia do bootloader, 0x100 bytes no
	 * inicio do segmento) e o que mais for marcado .dromro.
	 *
	 * O bootloader mapeia o segmento *inteiro* em paginas de 64 KB da
	 * MMU do cache; como a MMU e' compartilhada entre I e D, o DROM
	 * ocupa as entradas 64.. (0x3C400020) e o IROM as 0..5
	 * (0x42000020) sem colisao -- ver port-plan §50.
	 *
	 * O root FS NAO mora mais aqui (era o teto de 4 paginas de MMU =
	 * 262.144 B): ele fica na particao `rootfs' e o kernel a le' pela
	 * janela de 0x3D000000 (entradas 256..511) -- ver flash.c e
	 * docs/port-plan.md §67.  A secao .dromro fica vazia (o
	 * _dromro_start/_dromro_end continuam existindo para quem quiser
	 * dados read-only no DROM; hoje o segmento DROM tem 1 pagina). */
	.rodata : ALIGN(16)
	{
		KEEP(*(.app_desc))
		. = ALIGN(16);
		_dromro_start = .;
		*(.dromro)
		/* rodata do blob de WiFi (round 71).  wifi/extract.py renomeia
		 * `.rodata*' -> `.wifiro*' nos objetos extraidos; o linker poe
		 * aqui, no DROM (flash, lido pela janela do cache).  Sao ~51 KB
		 * e o DROM tem 64 KB (uma pagina da MMU); o ASSERT no fim deste
		 * arquivo avisa se passar.  O motivo e' DRAM: com esta mudanca
		 * o blob custa ~14 KB de DRAM (data+bss) em vez de ~65 KB. */
		*(.wifiro .wifiro.* .wifiro_*)
		/* Floating point (docs/float.md): fdlibm's and dtoa's constant
		 * tables, the Math module's function table (Mathmodtab: only
		 * read, by builtinmod) and its names.  ~5.4 KB that would
		 * otherwise be DRAM. */
		*libmath.a:*(.rodata .rodata.*)
		*libinterp/math.o(.rodata .rodata.* .data.Mathmodtab)
		_dromro_end = .;
	} > drom

	/* Trampoline de boot: roda da IRAM (nao depende do cache/IROM). */
	.iram.text : ALIGN(4)
	{
		_iram_start = .;
		KEEP(*(.iram.text))
		_iram_end = .;
	} > iram

	/* BUGFIX round 81: copia IRAM do psram_romcall + suspensao dos
	 * caches para a escrita da flash (ver flashwr_safe em l.s).  Secao
	 * propria DEPOIS do .iram.text para nao empurrar o _startup (o
	 * entry tem que continuar 0x40378004). */
	.iram.flash : ALIGN(4)
	{
		KEEP(*(.iram.flash))
		_iramflash_end = .;
	} > iram

	/* Hot code in IRAM (IRAMHOT=1, docs/reterminal-perf.md).  Everything
	 * else executes from flash through the I-cache; the Dis loop, the
	 * decode table, heap/GC, the pool allocator and memdraw are the
	 * paths a tap spends its time in.  iramhot.ld is generated by the
	 * Makefile (the object list, or nothing with IRAMHOT=0).  IRAM only
	 * takes 32-bit loads: fine for code and for -mtext-section-literals
	 * (l32r); .rodata stays in .dramro.  The block is rounded to 4 KB so
	 * the DRAM that follows starts on a page. */
	.iram.hot : ALIGN(4)
	{
		_iramhot_start = .;
		INCLUDE iramhot.ld
		. = ALIGN(4096);
		_iramhot_end = .;
	} > iram

	/* ATENCAO: nao acrescente codigo em .iram.text -- o pool de
	 * literais dessa secao e' emitido no comeco dela, entao qualquer
	 * coisa nova empurra o _startup e o entry da imagem deixa de ser
	 * 0x40378004 (foi o que aconteceu no round 78 com o flashcmdiram;
	 * o codigo de flash acabou indo para a ROM, ver flashwr.c).  Se
	 * precisar de IRAM de novo, crie uma secao propria aqui. */

	/* Um unico segmento IROM, comecando em 0x42000020.
	 *
	 *   0x42000400  _vecbase, alinhado em 1 KB (exigencia do VECBASE)
	 *   ...         .literal/.text de cada objeto (GCC -mtext-section-literals)
	 * (o root FS nao fica aqui: veja .dramro abaixo)
	 */
	.irom : ALIGN(4) SUBALIGN(4)
	{
		_irom_start = .;
		. = ALIGN(1024);
		KEEP(*(.vecbase))
		/* por objeto: .literal.foo imediatamente antes de .text.foo,
		 * para o l32r (que so' olha para tras) alcancar o literal */
		*(.literal .literal.* .text .text.*)
		/* Codigo do blob de WiFi (round 71).  Estes nomes de secao
		 * sao os do build da IDF; no IDF eles vao para a IRAM quando
		 * a opcao *_IRAM_OPT esta' ligada.  Aqui vao TODOS para o
		 * IROM: rodamos com o cache de instrucao ligado o tempo
		 * todo (o unico uso de IRAM do port e' o trampoline de
		 * boot, 4 KB), e o §70.6 documenta o preco (ISR do MAC com
		 * o cache desligado daria instruction fetch error -- nao
		 * desligamos o cache em lugar nenhum).  O `.iram1' do
		 * libphy (7,2 KB) entra aqui pelo mesmo motivo. */
		*(.iram1 .iram1.*)
		*(.wifi0iram .wifi0iram.*)
		*(.wifirxiram .wifirxiram.*)
		*(.wifislpiram .wifislpiram.*)
		*(.wifiorslpiram .wifiorslpiram.*)
		*(.wifislprxiram .wifislprxiram.*)
		*(.wifiextrairam .wifiextrairam.*)
		*(.coexiram .coexiram.*)
		*(.coexsleepiram .coexsleepiram.*)
		_irom_end = .;
	} > irom

	/* D/IRAM is one SRAM seen twice (offset 0x6F0000): start the DRAM
	 * sections after the D alias of the end of the IRAM sections. */
	.dramro (MAX(_iramhot_end, 0x40379000) - 0x6F0000) : ALIGN(8)
	{
		*(.rodata .rodata.*)
		/* strings de log do blob (rodata_wlog_*) e as tabelas
		 * regulatorias geradas por wifi/gen_reg.py */
		*(.rodata_*)
		. = ALIGN(4);
		/* Dados lidos byte a byte pelo devroot: o FS de console
		 * (fallback, rootimg-console) e as TABELAS do FS da particao
		 * (rootfs-full.c).  Fica na DRAM (janela D) porque no S3 a
		 * IRAM so' aceita acesso de 4 bytes e o IROM e'
		 * instruction-only; os BYTES do FS ficam na flash, lidos
		 * pela janela da MMU (flash.c) -- ver §47/§48/§67. */
		KEEP(*(.iromdata))
	} > dram

	.data : ALIGN(4)
	{
		*(.data .data.*)
		/* .dram1 = "dado que precisa ficar na DRAM" (DRAM_ATTR da
		 * IDF, ex. descritores de DMA do blob) */
		*(.dram1 .dram1.*)
	} > dram

	.bss (NOLOAD) : ALIGN(4)
	{
		edata = .;
		_bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		_bss_end = .;
		end = .;
	} > dram

	_stack_top = ORIGIN(dram) + LENGTH(dram) - 16;

	/* The boot stack (the context that runs main(), and the WiFi init
	 * and start under it) grows down from _stack_top.  It has 12 KB:
	 * the pool ends at DRAM_TOP-KSTACK_RESERVE (mem.h, confinit), which
	 * is 4 KB above the last 16 KB of this region, since the region stops
	 * 4 KB short of DRAM_TOP.  proc.c guards the bottom (bootstackinit)
	 * and /dev/stackstat says how much was used.  .bss stays out of the
	 * 16 KB, and nothing else reserves that space.  Round
	 * 27/28: .bss had grown into it and the blob's init, deep in the
	 * boot stack, overwrote fmtalloc -- the next print jumped into data. */
	ASSERT(_bss_end <= ORIGIN(dram) + LENGTH(dram) - 0x4000,
		".bss runs into the 16 KB boot stack at the top of DRAM")

	/* O DROM tem que caber em UMA pagina de 64 KB da MMU do cache: o
	 * bootloader (e o ckimage.py) so' mapeiam o primeiro segmento DROM.
	 * Hoje so' o app_desc (0x100 B) mora aqui; se um dia o rodata do
	 * blob mudar para ca', este ASSERT e' o que avisa. */
	ASSERT(_dromro_end - ORIGIN(drom) <= 0x10000, "DROM is over 64 KB")

	/DISCARD/ : { *(.comment) *(.note*) *(.xtensa.info) }
}
