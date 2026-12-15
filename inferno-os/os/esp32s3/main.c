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
 * Initial Dis module.  The default is the glass console (/dis/vt.dis): the
 * shell runs inside it, drawn on the panel, and `wm' hands the glass to
 * the window manager.  Other inits by flag:
 *   make image INITMOD=/dis/sh.dis       # shell on the UART only
 *   make image INITMOD=/dis/wm/wm.dis    # window manager at boot
 * The console FS embedded in DRAM (the fallback when the rootfs partition
 * is refused, see rootsel.c) only has sh: then the boot uses FALLBACKMOD.
 */
#ifndef INITMOD
#define	INITMOD	"/dis/vt.dis"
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
	.version = "inferno-esp32s3",
	.project_name = "inferno",
	.time = "00:00:00",
	.date = "Nov 05 2026",
	.idf_ver = "v5.5.6",
};

Mach	Mach0;
Mach	*m = (Mach*)MACHADDR;
Proc	*up = 0;
Conf	conf;

char	*confname[MAXCONF];
char	*confval[MAXCONF];
int	nconf;

ulong	kerndate = 0;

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
	conf.ialloc = (conf.npage*BY2PG)/100;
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
	 */
	conf.nproc = psramok ? 32 : 8;
	conf.nmach = 1;
}


int	consoleprint = 1;
int	kprintmute;		/* 1 = kernel print only to the ring (perf) */
char	*eve = "inferno";

extern ulong _stack_top;
/* select the devroot tables: full FS from DROM or console on DRAM */
extern void rootfsinit(void);
extern int rootfsfull;
extern void quotefmtinstall(void);
int	cflag;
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
	/*
	 * FIRST thing: take the power latch (PWR_HOLD=GPIO45,
	 * PWR_LOCK=GPIO46).  On battery the 3.3 V rail only stays up while
	 * the user holds Power; the latch must be closed before they release
	 * the button.  No delay() or print(): the clock and console do not
	 * exist yet (see power.c and docs/port-plan.md §71).
	 */
	powerhold();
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
	 * depend on mapping order -- see docs/port-plan.md §50. */
	*(volatile ulong*)(0x600C5000 + 4*(DROM_BASE>>16 & 0x1ff)) = 1;
	uartputc(*(volatile uchar*)DROM_BASE == 0x32 ? 'Y' : 'N');
	/* Do NOT read bytes from IRAM: 0x4037xxxx only accepts 4-byte access.
	 * (The entry is now _startup in IRAM; reading *(uchar*)_startup gives
	 * LoadStoreError -- it was the 0x40378004 fault on the Sticky.) */
	uartputc('I');
	/* (D/IRAM alias probe removed: it read 0x40390000, the IRAM window --
	 * data access there is risky on silicon.) */
	uartputc(']');
	/* disarm the watchdogs the ROM/bootloader leaves armed */
	*(volatile ulong*)(0x60008000 + 0xB0) = 0x50D83AA1;	/* RTC WDT wprotect */
	*(volatile ulong*)(0x60008000 + 0x98) = 0;		/* RTC WDTCONFIG0 */
	*(volatile ulong*)(0x6001F000 + 0x64) = 0x50D83AA1;	/* TIMG0 WDT wprotect */
	*(volatile ulong*)(0x6001F000 + 0x48) = 0;		/* TIMG0 WDTCONFIG0 */
	uartputc('1'); uartputc('\n');
	print("stack_top=%p sp~%p\n", _stack_top, &conf);
	print("ps: %p (INTLEVEL=%lud EXCM=%d WOE=%d UM=%d)%s\n",
		bootps, bootps&0xf, (bootps>>4)&1, (bootps>>18)&1, (bootps>>5)&1,
		((bootps>>18)&1) ? "" : " -- WOE=0! forca em _startup");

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
	 * Energy profile (round 83, profile.c): applies CPU (80/160 MHz),
	 * beat period, touch wake interval and epd silence window.  The
	 * default is "equilibrado" = 160 MHz -- this unit's silicon already
	 * ran 160 in round 63 and the Limbo interpreter, the epd loops and
	 * the whole drawing path scale with the CPU.  BEFORE Dis and before
	 * the first frame, which is where the gain shows (the boot also gets
	 * shorter).
	 */
	profinit();
#ifdef CPUMHZ
	/* old knob, kept for comparison: CPUMHZ=1 changes nothing
	 * (cpuset only accepts 80/160) -- it was the old .imgconf bug. */
	cpuset(CPUMHZ);
#endif
	print("cpu: %d MHz (flash 80 / psram 40 intocados)\n", clockmhz);
	uartputc('6'); uartputc('\n');
	perfmark("clock");
#ifdef WINTEST
	/* synthetic register-window test: 24 nested call8 on top of
	 * psram_romcall (with the clock still masked).
	 * WINTEST=2 skips the boot test (kproc case debugging). */
#if WINTEST != 2
	{
		int r = wintestrun();
		print("wintest: boot %s (24 call8, r=%d)\n", r == 0 ? "ok" : "FALHOU", r);
	}
#endif
#endif

#ifdef WIFI
	/* WiFi shim (round 71, see docs/port-plan.md §70): builds the 120-slot
	 * vtable, registers it with the blob and calls a pure blob function.
	 * WIFI=2 goes further and calls esp_wifi_init_internal.  Nothing here
	 * enables an interrupt or touches the radio: it is the link/ABI test. */
	wifishiminit();
#endif

	print("\nInferno\n");
	if(psramok)
		print("esp32s3: %lud KB livres (%lud KB DRAM + %lud KB PSRAM), %d paginas\n",
			conf.npage*BY2PG/1024, bank0bytes/1024, bank1bytes/1024, conf.npage);
	else
		print("esp32s3: %lud KB livres (%lud KB DRAM, sem PSRAM), %d paginas\n",
			conf.npage*BY2PG/1024, bank1bytes/1024, conf.npage);
	print("psram: %s %s\n", psramstatus, psramdetail);
	print("psram: clk core=%d flash=%d psram=%d init=%d mr0=%2.2ux mr1=%2.2ux mr2=%2.2ux mr8=%2.2ux\n",
		psramclkcore, psramclkflash, psramclkpsram, psramclkinit,
		psrammr0, psrammr1, psrammr2, psrammr8);
	if(!psramok && psramnbad){
		print("psram: %d erros, 1o em %p (esperado %p, lido %p)\n",
			psramnbad, psrambadaddr, psrambadexp, psrambadgot);
	}
	print("drom[%p]=%p (esperado ABCD5432)\n", DROM_BASE, *(volatile ulong*)DROM_BASE);
	/* read the app_desc version[] string BYTE by byte: it is the same kind
	 * of access devroot does on root FS files (now in the flash window,
	 * 0x3D000000 -- see flash.c). */
	print("drom: version=\"%s\" base=%p\n", (char*)(DROM_BASE + 16), DROM_BASE);
	/* Mount the root FS from the `rootfs' partition (cache-MMU window,
	 * flash.c) and validate the 'RFS1' header + data sum; if the partition
	 * is not there (old image/table) it falls back to the console FS that
	 * lives in DRAM.  See rootsel.c and docs/port-plan.md §67. */
	rootfsinit();
	perfmark("rootfs");
	print("hello %s %d %c\n", "mundo", 42, 'x');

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
	 * BUGFIX round 81: flashwr touches PS/SPI1; print the interrupt state
	 * at the point where it ends.  `islo()' reads INTLEVEL from PS: 1 =
	 * interrupts open (the normal state from here on).
	 */
	print("boot: apos flashwr (int=%d ok=%d)\n", islo(), flashwrok);

	uartputc('7'); uartputc('\n');
	links();
	procinit();
	uartputc('8'); uartputc('\n');
	perfmark("proc");
	print("proc: criando processo\n");
	userinit();
	print("proc: schedinit\n");
	schedinit();
}

void
exit(int inpanic)
{
	USED(inpanic);
	for(;;)
		;
}

void
reboot(void)
{
	for(;;)
		;
}

void
halt(void)
{
	for(;;)
		;
}

void
dumpstack(void)
{
}

/*
 * Automatic framebuffer dump (RLE) after boot.
 *
 * OFF by default (FBDUMPMS=0): this port still has no timer interrupt
 * (clock.c), so there is no tsleep -- the delay is a delay()+sched() loop
 * that eats CPU and delays the boot (a lot in QEMU).  The normal trigger is
 * Ctrl-P on the console (uart.c), which dumps immediately.  For an
 * automatic dump:
 *   make image INITMOD=/dis/wm/wm.dis FBDUMPMS=20000
 */
#ifndef FBDUMPMS
#define FBDUMPMS 0
#endif

static void
fbdumpkproc(void *arg)
{
	int i;

	USED(arg);
	for(i = 0; i < FBDUMPMS/10; i++){
		delay(10);
		sched();
	}
	fbdump();
}

/*
 * Synthetic pointer injection, to validate the kernel -> #m/devpointer ->
 * wm path in QEMU (QEMU does not emulate the GT911):
 *
 *   make image INITMOD=/dis/wm/wm.dis TOUCHTEST=1
 *
 * Five seconds after boot (the wm has drawn), "drags" the pointer from
 * (120,60) to (240,120) and releases.  With the wm.b touch debug, the wm
 * paints the 7x7 mark at each point and the epd refreshes; the kernel log
 * shows the same events the GT911 will produce on silicon.
 */
#ifdef TOUCHTEST
static void
touchtestkproc(void *arg)
{
	static int px[] = {120, 150, 180, 210, 240};
	static int py[] = {60, 75, 90, 105, 120};
	int i;

	USED(arg);
	for(i = 0; i < 500; i++){
		delay(10);
		sched();
	}
	print("touch: TESTE sintetico (TOUCHTEST) sem GT911\n");
	mousetrack(1, px[0], py[0], 0);
	for(i = 1; i < nelem(px); i++){
		delay(20);
		sched();
		mousetrack(1, px[i], py[i], 0);
	}
	delay(20);
	sched();
	mousetrack(0, px[nelem(px)-1], py[nelem(px)-1], 0);
	print("touch: TESTE sintetico terminou\n");
	/* kproc must not return: kproctramp does `j 1b` and the CPU stays stuck */
	for(;;){
		delay(100);
		sched();
	}
}
#endif

#ifdef LATEINIT
static void	lateinitkproc(void*);
#endif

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
		kbind("#i", "/dev", MAFTER), kbind("#m", "/dev", MAFTER),
		kbind("#S", "/dev", MAFTER), kbind("#B", "/dev", MAFTER),
		kbind("#t", "/dev", MAFTER), kbind("#H", "/dev", MAFTER));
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
	print("boot: apos ramfs\n");
	datafsinit();
	print("boot: apos datafs\n");
	/* MCREATE: without that flag mount forbids creating inside the
	 * mounted directory ("mounted directory forbids creation") -- which
	 * is what the writable FS needs. */
	fsr = kbind("#R", "/tmp", MREPL|MCREATE);
	fsd = kbind("#P", "/data", MREPL|MCREATE);
	/*
	 * BUGFIX round 81: `int=` is the interrupt check after flashwr in a
	 * normal kproc context (the `boot: apos flashwr' still runs with the
	 * masked PS from main): 1 = open.  `fw=` confirms that flashwrinit
	 * left the partition ready.
	 */
	print("fs: /tmp=%d /data=%d int=%d fw=%d %s\n", fsr, fsd, islo(),
		flashwrok, (fsr < 0 || fsd < 0) ? up->env->errstr : "");
	kproc("uart", uartkproc, nil, 0);
	/* Power: the latch was already taken in main(); here only the state on
	 * the console and the Power button kproc (4 s panic, see power.c). */
	powerstatus();
	powerdump();
	kproc("power", powerkproc, nil, 0);
	/* Sticky e-ink panel (SSD1677).  If the probe fails, epdok stays 0, no
	 * kproc is created and the rest of the boot continues the same. */
	perfmark("epd0");
	epdinit();
	perfmark("epd");
	print("boot: apos epdinit (ok=%d)\n", epdok);
	if(epdok)
		kproc("epd", epdkproc, nil, 0);
	/*
	 * Capacitive touch (GT911, bit-banged I2C on GPIO2/3).  Back to the
	 * original place (before Dis): the previous round deferred this until
	 * after the first refresh and silicon went mute after the frame -- in
	 * this round the delta from the image that worked is zero.  It costs
	 * ~1.4 s (touch) + ~5.6 s (sensors) on silicon, but the first frame
	 * is what matters now and it comes later.
	 */
#ifdef LATEINIT
	/* touch and sensors AFTER the first frame: ~7 s of the ~11 s boot on
	 * silicon (touch 1.4 s + sensors 5.6 s).  The kproc waits for the
	 * first refresh to start (5 s cap). */
	kproc("lateinit", lateinitkproc, nil, 0);
#else
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	sensorsinit();
	perfmark("sens");
#endif
	/* The three physical buttons (GPIO4 Power, GPIO5 Up, GPIO6 Down).  In
	 * QEMU all three read 0 (the board's pull-up is missing), buttonsok
	 * stays 0, no kproc is created and the boot continues; device #B stays
	 * in the namespace (/dev/buttons, /dev/buttonsctl, /dev/buttonsinfo). */
	buttonsinit();
	perfmark("btn");
	/* buttonstest (BUTTONSTEST=4, QEMU only): the script injects events and
	 * the sampling kproc must not run (it would read the pins at 0 and
	 * generate false downs).  On the board/delivery buttonstest==0. */
	if(buttonsok && buttonstest == 0)
		kproc("buttons", buttonskproc, nil, 0);
	/* After epd/touch/sensors: the SYSTIMER is already on from epdinit and
	 * the console already runs; from here on the console kproc prints
	 * `beat: ...' every 5 s (see beat.c). */
	beatstart();
	if(FBDUMPMS > 0)
		kproc("fbdump", fbdumpkproc, nil, 0);
#ifdef TOUCHTEST
	kproc("touchtest", touchtestkproc, nil, 0);
#endif
#ifdef WINTEST
	/* 200 rounds with the SYSTIMER tick entering in the middle of the call8 */
	kproc("wintest", wintestkproc, nil, 0);
#endif

	/*
	 * Mesa font packs (round 79, see docs/port-plan.md §78): there is NO
	 * preload in the kernel.  Round 79 read the 5 packs here with
	 * kopen/kread and silicon measured the boot WORSE: +1.8 s in `dis0'
	 * (126 KB read from the flash window, no cache) and `mesa: init
	 * fonts' from 11.6 s to 16.2 s (the contention with `lateinit' got
	 * worse with PSRAM fuller).  The path that works is `openfont' ON
	 * DEMAND: 1 open of the `.pack' per family (~4 lib* calls, ~1.3 s)
	 * and the subfonts come from the pack's own RAM, with no open during
	 * compose.  That is: the pack gain (zero subfonts on the first frame)
	 * stays, the preload cost goes.  See this round's MERGE.md.
	 */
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
 * Late init (performance session): touch and sensors AFTER the first pixel.
 * Wait for the epd to FINISH the first refresh (the glass already has Mesa
 * painted) and only then pay the GT911 probe and the sensor I2C scan --
 * both cost reset/conversion delay() and print several lines on the
 * console.
 *
 * Round 82: the wait was `for(i<500){ delay(10); sched(); }' looking at
 * `epdrefstart' (the refresh *started*).  Two problems measured on silicon
 * (§82): (1) `delay(10)' is a busy loop -- the kproc spent 10 ms burning
 * CPU each iteration and the next iteration only came ~28 ms later, so the
 * 5 s loop lasted 19 s (late0=21.5 s) and stole ~half the CPU right at
 * font opening and the first frame compose (fonts=21.5 s, compose=11.4 s);
 * (2) waking at the *start* of the refresh put touch and sensors (7 s of
 * delay()) on top of the plane transfer and waveform.
 *
 * Now: a real `tsleep' (the 100 Hz tick wakes the kproc -- same path as
 * MESATEST's testwait) and the condition is `epdrefdone' (the refresh
 * finished).  45 s cap: if the panel does not exist (!epdok) the init
 * leaves immediately, and if a refresh hangs, the beat watchdog clears
 * epdok after two aborts -- this loop must not trap touch forever.
 */
#ifdef LATEINIT
static void
lateinitkproc(void *arg)
{
	int i;
	uvlong t0;

	USED(arg);
	t0 = perfnowus();
	for(i = 0; i < 4500; i++){
		if(epdrefdone > 0 || !epdok)
			break;
		tsleep(&up->sleep, return0, nil, 10);
	}
	/*
	 * The cap only matters when the panel is alive and no refresh ever
	 * finished: !epdok is a normal "no panel" exit and the watchdog
	 * already named it.  One line, not a loop: this wait runs once.
	 */
	if(epdrefdone == 0 && epdok)
		timeoutlog("epdrefdone", (ulong)(perfnowus() - t0), 1);
	perfmark("late0");
	/* Capacitive touch (GT911, bit-banged I2C on GPIO2/3).  If the probe
	 * fails -- in QEMU, which does not emulate the controller -- touchok
	 * stays 0 and the kproc is born sleeping; the boot continues the
	 * same. */
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	/* Sticky sensors: PCF8563 RTC, SHT40, LSM6DS3TR-C IMU and the GPIO48
	 * buzzer (device #S serves /dev/rtc, /dev/th, /dev/imu, /dev/buzzer
	 * and /dev/scan). */
	sensorsinit();
	perfmark("sens");
	/* kproc must not return (kproctramp does `j 1b`) */
	for(;;){
		delay(100);
		sched();
	}
}
#endif	/* LATEINIT */

/*
 * kproctramp (l.s) calls this when a kproc function returns.  Before, that
 * path was `j 1b': a silent full-CPU spin (interrupts enabled, no
 * preemption) that kills the console and looks exactly like a kernel hang.
 * A kproc must never return; if one does, park it (sleep) and name it --
 * the system stays alive and the next log line says which function it was.
 */
void
kprocreturn(void *fn)
{
	if(up == nil){
		print("kproc: funcao %p retornou sem up; parado\n", fn);
		for(;;)
			delay(100);
	}
	print("kproc: %s retornou (fn=%p); parado (bug: kproc nao pode retornar)\n",
		up->text, fn);
	for(;;)
		sleep(&up->sleep, return0, nil);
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
