/*
 * ESP32-S3 (Seeed reTerminal Sticky) memory and machine definitions.
 * Used from C and from the GNU assembler.
 *
 * The S3 has no virtual-memory MMU: KZERO is 0 and every pointer is a
 * physical address.  Flash/PSRAM are mapped by the cache MMU (64 KB
 * pages, mmu_hal / mmu_ll), which is not paging.  Code lives in IROM
 * (flash, execute in place), data in DRAM, and the bulk of the heap in
 * PSRAM (data only, never executable).
 */

/*
 * Sizes
 */
#define _K_		1024
#define _M_		1048576
#define _G_		1073741824
#define _T_		1099511627776UL
#define BI2BY		8
#define BI2WD		32
#define BY2WD		4
#define BY2V		8
#define BY2PG		4096
#define WD2PG		(BY2PG/BY2WD)
#define PGSHIFT		12
#define ROUND(s, sz)	(((s)+(sz-1))&~(sz-1))
#define PGROUND(s)	ROUND(s, BY2PG)
#define BIT(n)		(1<<n)
#define BITS(a,b)	((1<<(b+1))-(1<<a))

#define MAXMACH		1

/*
 * Time
 */
#define HZ		100			/* clock frequency */
#define MS2HZ		(1000/HZ)
#define TK2SEC(t)	((t)/HZ)
#define MS2TK(t)	((t)/MS2HZ)
#define TIMER_HZ	1000000			/* CCOMPARE counts at 1 MHz */
#define MS2TMR(t)	((ulong)(((uvlong)(t)*TIMER_HZ)/1000))
#define US2TMR(t)	((ulong)(((uvlong)(t)*TIMER_HZ)/1000000))

/*
 * Address spaces
 */
#define KZERO		0x00000000
#define MACHADDR	((ulong)&Mach0)
#define KTZERO		0x42000020		/* IROM, after the image header */
#define KSTACK		8192
/* reserva no topo do D/IRAM para a pilha de boot (o pool termina antes) */
#define KSTACK_RESERVE	(16*1024)

#define IROM_BASE	0x42000020
/* DROM do app.  0x3C400020 = entrada 64 da MMU do cache: as entradas
 * 0..5 sao do IROM e 128..255 sao da PSRAM (a MMU e' compartilhada entre
 * os barramentos I e D -- ver linker.ld e port-plan §50). */
#define DROM_BASE	0x3C400020
#define DRAM_BASE	0x3FC88000
/*
 * Mapa de SRAM do ESP32-S3 (soc.h + memory.ld da IDF):
 *
 *   0x40370000-0x40378000  cache de instrucoes (32 KB)   NAO USAR
 *   0x40378000-0x403E0000  D/IRAM visto pelo barramento I |
 *   0x3FC88000-0x3FCF0000  D/IRAM visto pelo barramento D | mesmos 416 KB
 *   0x3FCF0000-0x3FD00000  cache de dados (64 KB)        NAO USAR
 *
 * As duas janelas D/IRAM sao o MESMO silicio (offset 0x6F0000); somar as
 * duas contagens de paginas duplica memoria e, pior, o pool da IRAM cai
 * em cima do .data/.bss do kernel.  Por isso o pool usa so' a janela D.
 * O QEMU da Espressif nao modela esse alias (ver docs/port-plan.md §45).
 */
#define DRAM_TOP	0x3FCF0000		/* fim do D/IRAM */
#define DCACHE_BASE	0x3FCF0000		/* cache de dados: nao usar */
#define DCACHE_TOP	0x3FD00000
#define ICACHE_BASE	0x40370000		/* cache de instrucoes: nao usar */
#define ICACHE_TOP	0x40378000
#define PSRAM_BASE	0x3C000000
#define PSRAM_TOP	0x3E000000
/*
 * PSRAM octal (8 MB).  O bootloader nao a inicializa: o kernel mapeia as
 * 128 paginas de 64 KB em 0x3C800000-0x3D000000 (fora da pagina de DROM
 * do app, 0x3C010000) -- ver psram.c e docs/port-plan.md §50.
 *
 *   0x3C800000  framebuffer (128 KB reservados)
 *   0x3C820000  pool do Dis (o resto dos 8 MB)
 */
#define PSRAM_MAP_BASE	0x3C800000
#define PSRAM_MAP_SIZE	(8*1024*1024)
#define PSRAM_FB	PSRAM_MAP_BASE
#define PSRAM_FB_RESERVE 0x20000	/* 128 KB para o framebuffer */
#define PSRAM_POOL_BASE	(PSRAM_MAP_BASE + PSRAM_FB_RESERVE)
#define PSRAM_POOL_SIZE	(PSRAM_MAP_SIZE - PSRAM_FB_RESERVE)

/*
 * UART0
 */
#define UART0		0x60000000
#define UART_FIFO	(UART0+0x00)
#define UART_INT_ST	(UART0+0x04)
#define UART_INT_ENA	(UART0+0x08)
#define UART_INT_CLR	(UART0+0x0C)
#define UART_CLKDIV	(UART0+0x14)
#define UART_STATUS	(UART0+0x1C)
#define UART_CONF0	(UART0+0x20)

/*
 * Interrupts: the Xtensa has 32 interrupt levels/numbers, but Inferno only
 * needs a handful of sources.
 */
#define NINTR		32

#define	PADDR(p)	((ulong)(p))
#define	KADDR(a)	((void*)(a))
