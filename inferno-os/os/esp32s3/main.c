#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "version.h"

#define	MAXCONF	32
#define	IRAM_TOP		0x403E0000
/* 64 KB at the top of D/IRAM, below the data cache (see mem.h) */

/*
 * Initial Dis module.  The default is /dis/sysinit.dis: it applies the
 * settings in /data/config (attrdb) by writing the ctl files, then runs the
 * window system (/dis/wm/wmstart.dis), or sh where there is none.  The
 * kernel itself reads no configuration.  Other inits by flag:
 *   make image INITMOD=/dis/sh.dis       # shell on the UART only
 *   make image INITMOD=/dis/wm/wm.dis    # bare window manager, no client
 * The console FS embedded in DRAM (the fallback when the rootfs partition
 * is refused, see rootsel.c) only has sh: then the boot uses FALLBACKMOD.
 */
#define	DEFAULTINIT	"/dis/sysinit.dis"
#ifndef INITMOD
#define	INITMOD	DEFAULTINIT
#endif
#ifndef INITBINDI
#define	INITBINDI	0	/* 1: INITMOD binds #i itself */
#endif
#define	FALLBACKMOD	"/dis/sh.dis"

/*
 * The IDF bootloader requires an esp_app_desc_t (256 bytes, magic
 * 0xABCD5432) at the start of the image's first segment.
 */
typedef struct {
	ulong	magic_word;
	ulong	secure_version;
	ulong	reserv1[2];
	char		version[32];
	char		project_name[32];
	char		time[16];
	char		date[16];
	char		idf_ver[32];
	uchar		app_elf_sha256[32];
	ulong	reserv2[20];
} esp_app_desc_t;

__attribute__((section(".app_desc"), used))
static const esp_app_desc_t app_desc = {
	.magic_word = 0xABCD5432,
#ifdef KERNREV
	.version = "inferno " KERNREV,
#else
	.version = "inferno-esp32s3",
#endif
	.project_name = "inferno",
	.time = "00:00:00",
	.date = "Nov 05 2026",
	.idf_ver = "v5.5.6",
};

/* the kernel's version string, for /dev/ota (ota.c) */
char*
kernversion(void)
{
	return (char*)app_desc.version;
}

Mach	Mach0;
Mach	*m = (Mach*)MACHADDR;
Proc	*up = 0;
Conf	conf;

char	*confname[MAXCONF];
char	*confval[MAXCONF];
int	nconf;

ulong	kerndate = 0;

/* the largest malloc (with its 8 bytes of tags) that goes to the small pool */
#ifndef SMALLMAX
#define SMALLMAX	256
#endif
/* the smallest malloc that gets an arena of its own, freed with it */
#ifndef BIGMIN
#define BIGMIN		4096
#endif

static void
poolsizeinit(void)
{
	ulong nb;
	int chunk;

	nb = conf.npage*BY2PG;
	chunk = psramok ? 64*1024 : 16*1024;
	poolsize(mainmem, nb, 0);
	if(!psramok){
		/* Tight DRAM (~148 KB): a single pool, as before.  Splitting
		 * mainmem/heapmem here runs out of memory (each pool keeps its
		 * own chunks and there is no compaction between pools: "no free
		 * Blocks").  The price is that the GC can scan kernel allocations
		 * (the bug below), which only shows up with draw/wm -- and
		 * without PSRAM there is no memory for the wm anyway. */
		heapmem = mainmem;
		poolsize(imagmem, 64*1024, 0);
		poolsetchunk(mainmem, 16*1024);
		poolsetchunk(imagmem, 16*1024);
		return;
	}
	/* The Dis heap needs its OWN Pool.  The GC (libinterp/gc.c:
	 * rungc) walks every block of heapmem and treats each one as a
	 * Heap (Type* at +8), calling t->free(h, 1) on those in the sweep
	 * colour.  With `heapmem = mainmem' it also scanned the Dis, Prog,
	 * Chan and kernel-name stacks, whose contents are not a Heap: the
	 * "Type" was garbage and callx0 jumped to 0xff -> EXCCAUSE 20
	 * (fetch forbidden by the cache attribute).  That was the crash seen
	 * in wm/about (docs/port-plan.md §52).
	 *
	 * mainmem and heapmem share the same xalloc; each can reach the
	 * total, as before (the cap is only an arena limit per pool). */
	poolsize(heapmem, nb, 0);
	/* With PSRAM there is memory to spare: imagmem (memimage/Draw) can
	 * exceed the 64 KB that sufficed for the console. */
	poolsize(imagmem, 2*1024*1024, 0);
	/* Chunks that are too small make the pool grow in xalloc pieces and
	 * fragment; too large and they take space at once.  With 8 MB of
	 * PSRAM, 64 KB. */
	poolsetchunk(mainmem, chunk);
	poolsetchunk(heapmem, chunk);
	poolsetchunk(imagmem, 16*1024);
	/* malloc's small blocks in a pool of their own (alloc.c) */
	if(psramok){
		poolsetsmall(SMALLMAX);
		poolsetbig(BIGMIN);
	}
}

/* size of each bank in bytes (xinit() rewrites npage0/npage1 with the
 * final address, so we keep the sizes for the boot print) */
ulong	bank0bytes, bank1bytes;

void
confinit(void)
{
	extern char end[];
	ulong base;

	/*
	 * Dis pools.  PSRAM (when init succeeded) becomes the large bank;
	 * DRAM remains the smaller one.  xinit() adds the two (one xhole per
	 * bank) and the allocator sees everything as a single pool.
	 *
	 * Without PSRAM it falls back to the old arrangement: a single bank
	 * in the D window of D/IRAM (0x3FC88000-0x3FCF0000), with the
	 * framebuffer fixed just below the stack.
	 *
	 * The I window (0x40378000-0x403E0000) is the SAME silicon at offset
	 * 0x6F0000: adding the two counts duplicates memory and throws the
	 * pool on top of .data/.bss (see docs/port-plan.md §45.2).  Above
	 * 0x3FCF0000 is the 64 KB data cache, also outside the pool.
	 */
	base = PGROUND((ulong)end);

	if(psramok){
		/* bank 0: free DRAM (the framebuffer went to PSRAM) */
		conf.base0 = base;
		conf.npage0 = (DRAM_TOP - KSTACK_RESERVE - base)/BY2PG;
		/* bank 1: PSRAM, after the 128 KB framebuffer */
		conf.base1 = PSRAM_POOL_BASE;
		conf.npage1 = PSRAM_POOL_SIZE/BY2PG;
		conf.topofmem = PSRAM_MAP_BASE + PSRAM_MAP_SIZE;
	}else{
		conf.base0 = 0;
		conf.npage0 = 0;
		conf.base1 = base;
		conf.npage1 = (DRAM_TOP - KSTACK_RESERVE - screenmemsize() - base)/BY2PG;
		conf.topofmem = DRAM_TOP;
	}

	bank0bytes = conf.npage0*BY2PG;
	bank1bytes = conf.npage1*BY2PG;
	conf.npage = conf.npage0 + conf.npage1;
	/*
	 * Received frames not yet read (iallocb).  The usual 1% is 80 KB here,
	 * less than the 128 KB window one TCP connection offers.
	 */
	conf.ialloc = (conf.npage*BY2PG)/16;
	/*
	 * Procs: each costs sizeof(Proc) (~3 KB, almost all errlab[30]) in
	 * the pool, plus KSTACK (8 KB) when created.  With PSRAM there is
	 * room for the wm, the touch kproc and the clients' `spawn`; without
	 * PSRAM the ~148 KB pool barely fits the console and stays at 8, as
	 * before.
	 *
	 * The value 8 overflowed with touch: the extra kproc exhausted the
	 * table and the `newproc` of the wm's startinput hung at "no procs"
	 * (the wm has several spawns: ptrproc/wptrproc/kbdproc), freezing
	 * the boot -- see docs/port-plan.md §57.
	 *
	 * 16 -> 32 (consolidation): with Mesa the boot already spends 13
	 * slots (the Mesa VM, uart, power, epd, beat, lateinit, touch and the
	 * Dis machines that `release()` creates and leaves in
	 * `isched.idlevmq`), and each command of card 08 (terminal) asks for
	 * 1-2 more machines -- with 16 the table filled on the 3rd command
	 * and `newproc` slept at "no procs", freezing the sh and Mesa
	 * (measured in QEMU: 13 -> 15 -> 16/16 and the loop stopped).  The
	 * beat now shows `procs=N/16' for anyone checking.  32 slots = ~96 KB
	 * of Proc + 8 KB of stack per created proc, in the 8 MB PSRAM.
	 *
	 * 32 -> 64 (resilient 9P, docs/9p-resilient.md): every Dis process
	 * blocked in a system call holds a kernel proc, and a network
	 * mount needs several at once (export's workers, the aan link's
	 * readers, styxlisten, the mount driver).  A Sticky that serves and
	 * mounts over TCP at the same time went past 32 and stalled at
	 * "no procs".  The other 32 slots cost ~96 KB of PSRAM.
	 *
	 * 64 -> 128 (#171): a program with 64 blocked processes left no
	 * slot for the shell.  Past 128 the machine waits for one of them
	 * to come back, and goes on (dis.c, disneedvm).
	 */
	conf.nproc = psramok ? 128 : 8;
	conf.nmach = 1;
}

/*
 * Memory use for people (/dev/memstat, the `beat:' line, wm/memory).
 *
 * The allocator joins the two memories in a single pool, so /dev/memory
 * says nothing about which one is filling up.  This splits it again by
 * bank: with PSRAM, bank 0 is the free part of the internal SRAM and
 * bank 1 the PSRAM; without it the only bank is SRAM.  "Used" is what
 * the allocator has handed out (pool chunks, Proc, kernel stacks...),
 * so the pools' own free space inside those chunks counts as used here.
 */
void
memstat(ulong *sused, ulong *stotal, ulong *pused, ulong *ptotal)
{
	ulong free0, free1;

	xbankfree(&free0, &free1);
	if(psramok){
		*stotal = bank0bytes;
		*sused = bank0bytes - free0;
		*ptotal = bank1bytes;
		*pused = bank1bytes - free1;
	}else{
		*stotal = bank1bytes;
		*sused = bank1bytes - (free0 + free1);
		*ptotal = 0;
		*pused = 0;
	}
}

/*
 * /dev/memstat: one line per memory, "used/total" of the allocator in KB
 * and the fixed part that the allocator never sees:
 *
 *   sram 9/32K kernel 384K
 *   psram 453/7792K fb 400K
 *
 * kernel = the rest of the 416 KB D/IRAM window (IRAM code, .data, .bss,
 * boot stack); fb = the framebuffer reserve (in PSRAM, or at the top of
 * the SRAM when there is no PSRAM, where the psram line reads 0/0K).
 */
int
memstatstr(char *buf, int n)
{
	ulong su, st, pu, pt, fb, kern;

	memstat(&su, &st, &pu, &pt);
	fb = psramok ? PSRAM_FB_RESERVE : screenmemsize();
	kern = (DRAM_TOP - DRAM_BASE) - st;
	if(psramok)
		return snprint(buf, n, "sram %lud/%ludK kernel %ludK\npsram %lud/%ludK fb %ludK\n",
			(su+1023)/1024, st/1024, kern/1024,
			(pu+1023)/1024, pt/1024, fb/1024);
	kern -= fb;
	return snprint(buf, n, "sram %lud/%ludK kernel %ludK fb %ludK\npsram 0/0K\n",
		(su+1023)/1024, st/1024, kern/1024, fb/1024);
}


int	consoleprint = 1;
int	kprintmute;		/* 1 = kernel print only to the ring (perf) */
char	*eve = "inferno";

extern ulong _stack_top[];
/* select the devroot tables: full FS from DROM or console on DRAM */
extern void rootfsinit(void);
extern int rootfsfull;
extern void quotefmtinstall(void);
/* compile Dis modules to Xtensa at load time (JIT=1, /dev/jit) */
#ifdef JIT
int	cflag = JIT;
#else
int	cflag;
#endif
int	keepbroken;
ulong	bootps;			/* PS that the bootloader/ROM handed the app */



void
archreset(void)
{
}

void
archconfinit(void)
{
}

void
machinit(void)
{
	memset(m, 0, sizeof(Mach));
}

void
main(void)
{
	/*
	 * Interrupts masked for the whole boot: the first process enables
	 * them (kproctramp does rsil 0), after the kernel is up -- the
	 * opposite would let a SYSTIMER tick enter in the middle of the
	 * PSRAM/epd init.  The returned value is the PS the ROM/bootloader
	 * left; it tells whether WOE (window overflow enable) came on (see
	 * docs/port-plan.md §69).
	 */
	bootps = splhi();
	/* the pool ends where the boot stack begins (confinit) */
	bootstackinit((ulong*)(DRAM_TOP - KSTACK_RESERVE), _stack_top);
	/*
	 * FIRST thing: whatever the board must do before anything else (the
	 * Sticky takes its power latch here).  No delay() or print(): the
	 * clock and console do not exist yet.  See os/<board>/board.c.
	 */
	boardearly();
#ifdef FAULTTEST
	{
		extern void clockpreset(void);

		clockpreset();		/* clock.c; before the first perfmark */
	}
#endif
	/*
	 * The main() mark is the first thing after the latch: the SoC
	 * SYSTIMER counts from reset, so this number includes ROM + second
	 * stage bootloader -- the "reset -> app" that the IDF bootloader
	 * measures only in part (see docs/port-plan.md §77).
	 */
	perfmark("app");
	memset(m, 0, sizeof(Mach));
	conf.nmach = 1;

	uartputc('[');
	/* App DROM: DROM_BASE is the esp_app_desc_t of segment 0; the
	 * segment is at offset 0x20 of the image, i.e. flash page 1 (app at
	 * 0x10000).  The cache MMU is shared between the I and D buses: that
	 * is why DROM lives in entry 64 (0x3C400020) and not at 0x3C010020,
	 * which collides with the 2nd IROM page.  The bootloader maps DROM,
	 * but we rewrite the entry (harmless if already right) so we do not
	 * depend on mapping order -- see docs/port-plan.md §50.
	 * With A/B slots (OTA) the app is not always at 0x10000: the
	 * bootloader maps the page of the slot it chose, so the entry is
	 * rewritten only when it is not a valid flash mapping (bit 14 =
	 * invalid, bit 15 = PSRAM); flash.c reads it to find the slot. */
	if(*(volatile ulong*)(0x600C5000 + 4*(DROM_BASE>>16 & 0x1ff)) & (3<<14))
		*(volatile ulong*)(0x600C5000 + 4*(DROM_BASE>>16 & 0x1ff)) = 1;
	uartputc(*(volatile uchar*)DROM_BASE == 0x32 ? 'Y' : 'N');
	/* Do NOT read bytes from IRAM: 0x4037xxxx only accepts 4-byte access.
	 * (The entry is now _startup in IRAM; reading *(uchar*)_startup gives
	 * LoadStoreError -- it was the 0x40378004 fault on the Sticky.) */
	uartputc('I');
	/* (D/IRAM alias probe removed: it read 0x40390000, the IRAM window --
	 * data access there is risky on silicon.) */
	uartputc(']');
	/* of the watchdogs the ROM/bootloader leaves armed, the RTC one goes
	 * on with a longer limit, for the boot (health.c), and TIMG0's stops */
	healthboot();
	*(volatile ulong*)(0x6001F000 + 0x64) = 0x50D83AA1;	/* TIMG0 WDT wprotect */
	*(volatile ulong*)(0x6001F000 + 0x48) = 0;		/* TIMG0 WDTCONFIG0 */
	uartputc('1'); uartputc('\n');
	print("stack_top=%p sp~%p\n", _stack_top, &conf);
	print("ps: %p (INTLEVEL=%lud EXCM=%d WOE=%d UM=%d)%s\n",
		bootps, bootps&0xf, (bootps>>4)&1, (bootps>>18)&1, (bootps>>5)&1,
		((bootps>>18)&1) ? "" : " -- WOE=0! force it in _startup");

	/* Exception vectors BEFORE touching PSRAM: if init (or the test)
	 * faults, our handler prints cause/epc/vaddr instead of letting the
	 * PC fall into the ROM vector.  `print' is still silent (uartinstall
	 * is missing), but uartputc of the markers works. */
	trapinit();
	/* empty interrupt handler table and INTENABLE=0 (no driver enables
	 * anything until clockinit) */
	intrinit();
	uartputc('P');
	psraminit();
	uartputc('p'); uartputc('\n');
	perfmark("psram");

	confinit();
	uartputc('2'); uartputc('\n');
	xinit();
	uartputc('3'); uartputc('\n');
	perfmark("mem");
	poolinit();
	poolsizeinit();
	uartputc('4'); uartputc('\n');
	uartinstall();
	uartputs("A", 1);
	print("X");
	uartputs("B", 1);
	printinit();
	/*
	 * Deferred console (perf): from here until the first refresh the
	 * UART stays quiet and the text goes only to the /dev/log ring;
	 * epd.c's klogconsole(1) flushes everything in order once the glass
	 * already has Mesa.  Only diagnostics change time -- ~0.6 s of UART
	 * leaves the critical path of the first pixel.
	 */
	/* klogconsole(0); -- deferred console DISABLED in this round: 0.6 s of
	 * UART is not worth hiding the log of what is still being debugged */
	/* %q/%Q of print: wmclient/wm send "!reshape ... %q" and without this
	 * %q comes out literal and the wm rejects the request ("unkown
	 * placement method"), leaving the client window unmapped.  The emu
	 * calls quotefmtinstall() in main (emu/port/main.c); the kernel did
	 * not. */
	quotefmtinstall();
	uartputc('5'); uartputc('\n');
	clockinit();
	clockdump();
	clockdiag();
	/*
	 * Energy profile (round 83, profile.c): applies CPU (80/160/240 MHz),
	 * beat period, touch wake interval and epd silence window.  The
	 * default is "balanced" = 160 MHz -- this unit's silicon already
	 * ran 160 in round 63 and the Limbo interpreter, the epd loops and
	 * the whole drawing path scale with the CPU.  BEFORE Dis and before
	 * the first frame, which is where the gain shows (the boot also gets
	 * shorter).
	 */
	profinit();
	print("cpu: %d MHz (flash 80 / psram 40 intocados)\n", clockmhz);
	uartputc('6'); uartputc('\n');
	perfmark("clock");
#ifdef JITTEST
	jittest();
#endif
#ifdef FAULTTEST
	poolfaulttest();
#endif
#ifdef WINTEST
	/* synthetic register-window test: 24 nested call8 on top of
	 * psram_romcall (with the clock still masked).
	 * WINTEST=2 skips the boot test (kproc case debugging). */
#if WINTEST != 2
	{
		int r = wintestrun();
		print("wintest: boot %s (24 call8, r=%d)\n", r == 0 ? "ok" : "FAILED", r);
	}
#endif
#endif

	/* a fault that killed the console last boot left a record in RTC
	 * memory (intr.c); print it before anything can fault again */
	faultrecprint();
	healthinit();

#ifdef WIFI
	/* WiFi shim (round 71, see docs/port-plan.md §70): builds the 120-slot
	 * vtable, registers it with the blob and calls a pure blob function.
	 * WIFI=2 goes further and calls esp_wifi_init_internal.  Nothing here
	 * enables an interrupt or touches the radio: it is the link/ABI test. */
	wifishiminit();
#endif

	print("\nInferno\n");
	if(psramok)
		print("esp32s3: %lud KB free (%lud KB DRAM + %lud KB PSRAM), %d pages\n",
			conf.npage*BY2PG/1024, bank0bytes/1024, bank1bytes/1024, conf.npage);
	else
		print("esp32s3: %lud KB free (%lud KB DRAM, no PSRAM), %d pages\n",
			conf.npage*BY2PG/1024, bank1bytes/1024, conf.npage);
	print("psram: %s %s\n", psramstatus, psramdetail);
	print("psram: clk core=%d flash=%d psram=%d init=%d mr0=%2.2ux mr1=%2.2ux mr2=%2.2ux mr8=%2.2ux\n",
		psramclkcore, psramclkflash, psramclkpsram, psramclkinit,
		psrammr0, psrammr1, psrammr2, psrammr8);
	if(!psramok && psramnbad){
		print("psram: %d errors, first at %p (expected %p, read %p)\n",
			psramnbad, psrambadaddr, psrambadexp, psrambadgot);
	}
	print("drom[%p]=%p (expected ABCD5432)\n", DROM_BASE, *(volatile ulong*)DROM_BASE);
	/* read the app_desc version[] string BYTE by byte: it is the same kind
	 * of access devroot does on root FS files (now in the flash window,
	 * 0x3D000000 -- see flash.c). */
	print("drom: version=\"%s\" base=%p\n", (char*)(DROM_BASE + 16), DROM_BASE);
	/* Mount the root FS from the `rootfs' partition (cache-MMU window,
	 * flash.c) and validate the 'RFS1' header + data sum; if the partition
	 * is not there it falls back to the console FS that
	 * lives in DRAM.  See rootsel.c and docs/port-plan.md §67. */
	rootfsinit();
	perfmark("rootfs");
	print("hello %s %d %c\n", "world", 42, 'x');

	/*
	 * Writes to the `data' partition (round 78): flashwr.c finds the
	 * partition in the table (already mapped by flashinit/rootfsinit),
	 * maps its own window (0x3DF00000) and prepares SPI1.  Failure is not
	 * fatal: without the partition /data simply does not exist (/tmp is
	 * RAM).
	 */
	flashwrinit();
#ifdef FLASHWRTEST
	flashwrprobe();
#endif
	/*
	 * A/B slots (ota.c): which slot runs, the otadata entries and, on a
	 * trial boot, the self-test (root FS refused -> back to the other
	 * slot at once) and the RTC watchdog for the deadline.
	 */
	otainit();
	/*
	 * BUGFIX round 81: flashwr touches PS/SPI1; print the interrupt state
	 * at the point where it ends.  `islo()' reads INTLEVEL from PS: 1 =
	 * interrupts open (the normal state from here on).
	 */
	print("boot: after flashwr (int=%d ok=%d)\n", islo(), flashwrok);

	uartputc('7'); uartputc('\n');
	links();
	procinit();
	uartputc('8'); uartputc('\n');
	perfmark("proc");
	print("proc: creating process\n");
	userinit();
	print("proc: schedinit\n");
	schedinit();
}

void
exit(int inpanic)
{
	if(inpanic)
		crashreset();
	reboot();
}

/*
 * Software system reset: RTC_CNTL_OPTIONS0_REG bit 31 (SW_SYS_RST) resets
 * the digital core and the CPUs; the ROM and the bootloader run again,
 * PSRAM and the flash contents (/data) survive.
 */
void
reboot(void)
{
	splhi();
	*(volatile ulong*)0x60008000 |= 1UL<<31;
	for(;;)
		;
}

/*
 * Stop on purpose (/dev/sysctl halt): no watchdog brings it back, except
 * the one of a trial boot nobody confirmed (ota.c).
 */
void
halt(void)
{
	print("halted\n");
	delay(50);		/* the console sends it */
	splhi();
	wdtpause();
	if(!otaontrial())
		rwdtoff();
	for(;;)
		__asm__ __volatile__("waiti 15" ::: "memory");
}

void
dumpstack(void)
{
}

void
kdemoproc(void *arg)
{
	Osenv *o;
	int fsr, fsd;

	USED(arg);
	uartputc('9'); uartputc('\n');
	chandevreset();
	chandevinit();
	uartputc('10'); uartputc('\n');

	o = up->env;
	o->pgrp->slash = namec("#/", Atodir, 0, 0);
	cnameclose(o->pgrp->slash->name);
	o->pgrp->slash->name = newcname("/");
	o->pgrp->dot = cclone(o->pgrp->slash);

	/* devices in the namespace */
	print("bind c=%d p=%d s=%d e=%d i=%d m=%d S=%d B=%d t=%d H=%d\n",
		kbind("#c", "/dev", MREPL), kbind("#p", "/prog", MREPL),
		kbind("#s", "/chan", MREPL), kbind("#e", "/env", MREPL),
		-1 /* #i: after /data, see below */, kbind("#m", "/dev", MAFTER),
		kbind("#S", "/dev", MAFTER), kbind("#B", "/dev", MAFTER),
		kbind("#t", "/dev", MAFTER), kbind("#H", "/dev", MAFTER));
	/* network: #I (IP stack) and #l (ether cards) on /net */
	print("bind net: I=%d l=%d\n",
		kbind("#I", "/net", MAFTER), kbind("#l", "/net", MAFTER));
	print("bind err: %s\n", up->env->errstr);
	/*
	 * Writable FS (round 78, ramfs.c):
	 *   #R -> /tmp   RAM (volatile): shell pipes, notes, compiling;
	 *   #P -> /data  log on the flash `data' partition (survives).
	 * The datafsinit reads the log and mounts the tree BEFORE the bind;
	 * without the `data' partition it leaves only the root (and the bind
	 * works the same).
	 */
	ramfsinit();
	print("boot: after ramfs\n");
	datafsinit();
	print("boot: after datafs\n");
	/* MCREATE: without that flag mount forbids creating inside the
	 * mounted directory ("mounted directory forbids creation") -- which
	 * is what the writable FS needs. */
	fsr = kbind("#R", "/tmp", MREPL|MCREATE);
	fsd = kbind("#P", "/data", MREPL|MCREATE);
	/* /fd (#d): auth/mkauthinfo, getauthinfo and others write to /fd/1 */
	if(kbind("#d", "/fd", MREPL) < 0)
		print("bind #d /fd: %s\n", up->env->errstr);
	/*
	 * #i (draw): binding it attaches the screen, and the screen scale
	 * (/dev/epdctl `scale N') can only change before that.  The scale is
	 * a setting, so the default init binds #i itself after writing it
	 * (appl/sticky/cmd/sysinit.b); any other init gets it here, unless
	 * the image says it does the same (INITBINDI=1, scripts/epdbench.sh).
	 */
	if(!rootfsfull || !INITBINDI && strcmp(INITMOD, DEFAULTINIT) != 0)
		print("bind i=%d\n", kbind("#i", "/dev", MAFTER));
	/*
	 * BUGFIX round 81: `int=` is the interrupt check after flashwr in a
	 * normal kproc context (the `boot: apos flashwr' still runs with the
	 * masked PS from main): 1 = open.  `fw=` confirms that flashwrinit
	 * left the partition ready.
	 */
	print("fs: /tmp=%d /data=%d int=%d fw=%d %s\n", fsr, fsd, islo(),
		flashwrok, (fsr < 0 || fsd < 0) ? up->env->errstr : "");
	/* OTA (#O): /dev/ota, /dev/otactl, /dev/otakernel, /dev/otarootfs */
	if(kbind("#O", "/dev", MAFTER) < 0)
		print("bind #O /dev: %s\n", up->env->errstr);
	/* health (#h): /dev/health, /dev/crashlog, /dev/stackstat */
	if(kbind("#h", "/dev", MAFTER) < 0)
		print("bind #h /dev: %s\n", up->env->errstr);
#ifdef FAULTTEST
	/* failures of I2C and of the flash (#F): /dev/faultctl */
	if(kbind("#F", "/dev", MAFTER) < 0)
		print("bind #F /dev: %s\n", up->env->errstr);
#endif
	otastart();
#ifdef BLE
	/* Bluetooth LE (#b): /dev/hci, /dev/hcictl; off until "on" */
	if(kbind("#b", "/dev", MAFTER) < 0)
		print("bind #b /dev: %s\n", up->env->errstr);
#endif
	kproc("uart", uartkproc, nil, 0);
	healthstart();
	/* light sleep after a while without input, when autosleep is set */
	kproc("sleep", sleepkproc, nil, 0);
#ifdef MEMTEST
	{
		extern void memtest(void*);

		kproc("memtest", memtest, nil, 0);
	}
#endif
#ifdef FAULTTEST
	{
		extern void kernfaulttest(void*);

		kproc("faulttest", kernfaulttest, nil, 0);
	}
#endif
	/* the board's devices: power button, panel, touch, sensors, buttons
	 * (os/<board>/board.c) */
	boardinit();
	/* After epd/touch/sensors: the SYSTIMER is already on from epdinit and
	 * the console already runs; from here on the console kproc prints
	 * `beat: ...' every 5 s (see beat.c). */
	beatstart();
#ifdef WINTEST
	/* 200 rounds with the SYSTIMER tick entering in the middle of the call8 */
	kproc("wintest", wintestkproc, nil, 0);
#endif

#ifdef WIFI
	/*
	 * WiFi Phase C: with the scheduler up, create the kprocs the blob
	 * asked for at boot (ppTask) and the ets_timer kproc, run the
	 * windowed-blocking self-test and (with a radio) scan.  See
	 * wifi/wifi.c and docs/port-plan.md §87.
	 */
	wifi_afterboot();
#endif
	print("disinit...\n");
	perfmark("dis0");
	disinit(rootfsfull ? INITMOD : FALLBACKMOD);
	perfmark("dis1");
	for(;;)
		;
}

/*
 * kproctramp (l.s) calls this when a kproc function returns.  Before, that
 * path was `j 1b': a silent full-CPU spin (interrupts enabled, no
 * preemption) that kills the console and looks exactly like a kernel hang.
 * A kproc must not return; if one does, name it and end it with pexit, so
 * its slot in the process table (64 of them) is not lost.  fn is not
 * printed: it comes from the stack slot the function reused.
 */
void
kprocreturn(void *fn)
{
	if(up == nil){
		print("kproc: function %p returned with no up; halted\n", fn);
		for(;;)
			delay(100);
	}
	print("kproc: %s returned; process ended\n", up->text);
	pexit("", 0);
}

/*
 * Prepare the process stack for kproctramp (see l.s).
 */
void
kprocchild(Proc *p, void (*func)(void*), void *arg)
{
	ulong *sp;

	/*
	 * 16-byte alignment: the windowed ABI requires SP aligned to 16 on
	 * function entry (`entry` subtracts the frame and the window spill
	 * writes at [SP-16..) / [SP-32..)).  smalloc() only guarantees 8, and
	 * with a crooked SP the 24 call8 of wintest, running on a kproc stack
	 * (PSRAM), gave a double exception inside _WindowOverflow8 -- while
	 * the same call from the boot stack (aligned) worked.
	 */
	sp = (ulong*)((((ulong)p->kstack + KSTACK) & ~15UL) - 16);
	sp[0] = (ulong)func;
	sp[1] = (ulong)arg;
	sp[2] = 0;
	sp[3] = 0;

	p->sched.pc = (ulong)kproctramp;
	p->sched.sp = (ulong)sp;
}

void
userinit(void)
{
	Proc *p;
	Osenv *o;

	p = newproc();
	o = p->env;
	o->fgrp = newfgrp(nil);
	o->pgrp = newpgrp();
	kstrdup(&o->user, "inferno");
	strcpy(p->text, "kdemoproc");
	p->fpstate = FPINIT;

	kprocchild(p, kdemoproc, nil);
	ready(p);
}
