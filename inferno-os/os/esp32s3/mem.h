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
/* reserve at the top of D/IRAM for the boot stack (the pool ends before it) */
#define KSTACK_RESERVE	(16*1024)
/* DRAM left free by DRAMSTACK (proc.c).  With the Bluetooth controller
 * linked in, what it takes when it is turned on (27 KB: its exchange
 * memory is written by the baseband over DMA and must be internal RAM;
 * in PSRAM every packet arrives as zeros) plus the reserve of ble/ble.c. */
#ifdef BLE
#define KSTACKDRAMRES	(34*1024)
#else
#define KSTACKDRAMRES	(16*1024)
#endif

#define IROM_BASE	0x42000020
/* app DROM.  0x3C400020 = entry 64 of the cache MMU: entries 0..5 are
 * IROM and 128..255 are PSRAM (the MMU is shared between the I and D
 * buses -- see linker.ld and port-plan §50). */
#define DROM_BASE	0x3C400020
#define DRAM_BASE	0x3FC88000
/*
 * ESP32-S3 SRAM map (soc.h + IDF memory.ld):
 *
 *   0x40370000-0x40378000  instruction cache (32 KB)   DO NOT USE
 *   0x40378000-0x403E0000  D/IRAM seen on the I bus |
 *   0x3FC88000-0x3FCF0000  D/IRAM seen on the D bus | same 416 KB
 *   0x3FCF0000-0x3FD00000  data cache (64 KB)          DO NOT USE
 *
 * The two D/IRAM windows are the SAME silicon (offset 0x6F0000); adding
 * the two page counts duplicates memory and, worse, the IRAM pool lands
 * on top of the kernel's .data/.bss.  That is why the pool uses only the
 * D window.  Espressif's QEMU does not model this alias (see
 * docs/port-plan.md §45).
 */
#define DRAM_TOP	0x3FCF0000		/* end of D/IRAM */
#define DCACHE_BASE	0x3FCF0000		/* data cache: do not use */
#define DCACHE_TOP	0x3FD00000
#define ICACHE_BASE	0x40370000		/* instruction cache: do not use */
#define ICACHE_TOP	0x40378000
#define PSRAM_BASE	0x3C000000
#define PSRAM_TOP	0x3E000000
/*
 * Octal PSRAM (8 MB).  The bootloader does not initialise it: the kernel
 * maps the 128 64-KB pages at 0x3C800000-0x3D000000 (outside the app's
 * DROM page, 0x3C010000) -- see psram.c and docs/port-plan.md §50.
 *
 *   0x3C800000  framebuffer (128 KB reserved)
 *   0x3C820000  Dis pool (the rest of the 8 MB)
 */
#define PSRAM_MAP_BASE	0x3C800000
#define PSRAM_MAP_SIZE	(8*1024*1024)
#define PSRAM_FB	PSRAM_MAP_BASE
#ifndef PSRAM_FB_RESERVE
#define PSRAM_FB_RESERVE 0x20000	/* 128 KB for the framebuffer */
#endif
#define PSRAM_POOL_BASE	(PSRAM_MAP_BASE + PSRAM_FB_RESERVE)
#define PSRAM_POOL_SIZE	(PSRAM_MAP_SIZE - PSRAM_FB_RESERVE)

/*
 * UART0
 */
#define UART0		0x60000000
#define UART_FIFO	(UART0+0x00)
#define UART_INT_RAW	(UART0+0x04)
#define UART_INT_ST	(UART0+0x08)
#define UART_INT_ENA	(UART0+0x0C)
#define UART_INT_CLR	(UART0+0x10)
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
