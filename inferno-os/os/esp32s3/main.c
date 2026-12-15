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
 * Initial Dis module.  The shell is the bring-up target on silicon; the
 * wm (which today stops at the known about/spawn bug) can be started by
 * hand from the shell:  wm
 * To go back to the graphical demo at boot, compile with
 *   make image INITMOD=\"/dis/wm/wm.dis\"
 */
#ifndef INITMOD
#define	INITMOD	"/dis/sh.dis"
#endif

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

#ifdef MESATEST
/*
 * Synthetic Mesa tap script, ONLY for QEMU (QEMU does not emulate the
 * GT911).  Calls mousetrack() directly -- the same path the touch driver
 * uses -- with the gestures /dis/mesa.dis needs to validate: tap on a
 * card, tap on a tab, vertical swipe in the log, tap on "mesa", tap on
 * tab 03, horizontal swipe and card 07 (4 tones).
 *
 * Waits 6 s (Mesa drew and opened /dev/pointer), separates each gesture by
 * 3.5 s (the epd refresh in QEMU takes ~1 s) and prints the script.
 *   make image INITMOD=/dis/mesa.dis MESATEST=1 FBDUMPMS=0
 */
static void
testwait(int ms)
{
	/*
	 * real tsleep: delay() is calibrated on silicon and runs ~70x faster
	 * in QEMU, so the whole script used to fit before Mesa opened
	 * /dev/pointer.  With the 100 Hz tick from round 69 the alarm wakes
	 * the kproc in the requested time on both.
	 */
	tsleep(&up->sleep, return0, nil, ms);
}

static void
testtap(int x, int y)
{
	mousetrack(1, x, y, 0);
	testwait(120);
	mousetrack(0, x, y, 0);
}

static void
testswipe(int x0, int y0, int x1, int y1)
{
	int i, dx, dy;

	mousetrack(1, x0, y0, 0);
	dx = (x1 - x0) / 4;
	dy = (y1 - y0) / 4;
	for(i = 1; i <= 4; i++){
		testwait(40);
		mousetrack(1, x0 + dx*i, y0 + dy*i, 0);
	}
	testwait(40);
	mousetrack(0, x1, y1, 0);
}

/*
 * Dump the framebuffer AFTER the epd refresh finished (3 s) and without
 * console noise: screen.c's fbdump() zeroes consolelogputs and sets
 * beatquiet, so the dump comes out clean on the UART.  It is the QEMU
 * screenshot.
 */
static void
testdump(char *name)
{
	int i;

	/* 2 s for Mesa to compose/commit the gesture; then wait for the epd
	 * to go quiet (dirty or refresh in progress) before the fbdump burst
	 * -- an "epd: r#" in the middle corrupts the RLE. */
	testwait(5000);
	/*
	 * Wait for the panel to go quiet.  The cap is large on purpose: in
	 * QEMU tsleep and the epd clock do not run on the same scale (the
	 * epd's 1.8 s silence can be worth more than 10 s of tsleep) and an
	 * "epd: r#" in the middle of the RLE corrupts the whole dump.
	 */
	for(i = 0; i < 600 && epdbusy(); i++)
		testwait(200);
	testwait(1000);
	print("MESADUMP %s\n", name);
	fbdump();
	for(i = 0; i < 100 && epdbusy(); i++)
		testwait(100);
	testwait(200);
}

#if MESATEST == 3
/*
 * Card 06 (SISTEMA) variant, QEMU ONLY: open the card, tap the "som" row
 * (on), open card 07 through "sobre", go back and turn sound off again.
 * The log must show the kernel global changing
 * (`buttons: som ligado/desligado`), Mesa agreeing (`mesa: som ...`) and
 * the toggle in a partial.
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest3: ficha 06 (SISTEMA), som desligado\n");
	testtap(297, 228);
	testdump("sistema-off");

	print("mesatest3: tap na linha som (200,52) -> ligar\n");
	testtap(200, 52);
	testdump("sistema-on");

	print("mesatest3: tap na linha sobre (200,148) -> ficha 07\n");
	testtap(200, 148);
	testdump("sobre");

	print("mesatest3: volta a mesa e reabre a ficha 06\n");
	testtap(40, 228);
	testwait(1200);
	testtap(297, 228);
	testwait(1200);
	print("mesatest3: tap na linha som (200,52) -> desligar\n");
	testtap(200, 52);
	testdump("sistema-off2");

	print("mesatest3: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 4
/*
 * Virtual keyboard script (QEMU ONLY, with BUTTONSTEST=4): the 5+6 gesture
 * for 4 s opens card 03 (field in focus), the synthetic taps type
 * "olá mundo" (with the accent, via layer 123 and back), Enter saves the
 * note in the log, a short gesture (1.5 s) does NOT toggle, the bottom
 * edge ↑ closes and reopens, and the 4 s gesture closes for good.  Each
 * dump waits for the epd; the taps have 700 ms of spacing (the devpointer
 * queue can lose the last event if the app is slower than the injection --
 * §87.5).
 */
static void
testkbdkey(int x, int y)
{
	testtap(x, y);
	testwait(700);
}

static void
mesatestgesto4(void)
{
	int i;

	/*
	 * Mesa's detector counts 4 s on the app clock; with the panel still
	 * refreshing, the epd kproc holds the CPU and the gesture tick is
	 * late (in QEMU the script's tsleep does not wait for the panel).
	 * Wait for the panel to go quiet before injecting the chord.
	 */
	for(i = 0; i < 300 && epdbusy(); i++)
		testwait(200);
	testwait(500);
	print("mesatest4: gesto ↑+↓ 4 s\n");
	btninject(5, 1);
	testwait(100);
	btninject(6, 1);
	testwait(4700);
	btninject(6, 0);
	btninject(5, 0);
	testwait(600);
}

static void
mesatestkproc(void *arg)
{
	USED(arg);
#if BUTTONSTEST != 4
#error "MESATEST=4 exige BUTTONSTEST=4 (injecao sintetica dos botoes)"
#endif
	testwait(6000);
	mesatestgesto4();
	testdump("kbd-open");

	print("mesatest4: digitando ola mundo (teclas 38x32)\n");
	testkbdkey(333, 88);		/* o */
	testkbdkey(333, 120);		/* l */
	testkbdkey(48, 184);		/* 123 -> simbolos */
	testkbdkey(29, 152);		/* á */
	testkbdkey(48, 184);		/* abc -> letras */
	testkbdkey(181, 184);		/* espaço */
	testkbdkey(295, 152);		/* m */
	testkbdkey(257, 88);		/* u */
	testkbdkey(257, 152);		/* n */
	testkbdkey(105, 120);		/* d */
	testkbdkey(333, 88);		/* o */
	testkbdkey(352, 184);		/* return: saves the note */
	testdump("kbd-typed");

	print("mesatest4: gesto curto (1,5 s) nao alterna\n");
	btninject(5, 1);
	testwait(100);
	btninject(6, 1);
	testwait(1800);
	btninject(6, 0);
	btninject(5, 0);
	testwait(600);
	print("mesatest4: (gesto curto nao alternou; sem dump)\n");

	print("mesatest4: borda ↑ fecha o teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(1500);

	print("mesatest4: borda ↑ reabre o teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(1500);

	print("mesatest4: gesto ↑+↓ 4 s -> teclado off\n");
	mesatestgesto4();
	testdump("kbd-closed");

	print("mesatest4: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 5
/*
 * Card 08 (terminal) script, QEMU ONLY.  Opens tab 08, taps the field
 * (virtual keyboard), types `echo oi` with the 38x32 keys, Enter -> the
 * output shows oi; then `cat /dev/time` (with layer 123 for the `/`),
 * `ls /dis` (fills the output), an ↑ in the history and a swipe on the
 * output.  Each step with a dump: it is the round's screenshot.
 *
 *   make image INITMOD=/dis/mesa.dis MESATEST=5 EPDPARTIAL=1 WIFI=1 BEAT=1
 *
 * The key coordinates are mesa.b's (KbX=10, KbY=72, 38x32); '^A' is the
 * layer key (123/abc) and the newline is Enter.
 */
static void
termkeyat(int x, int y)
{
	/* the (partial) refresh of the key takes ~1 s in QEMU: 1.2 s of spacing
	 * so the next event does not fall into the devpointer queue */
	testtap(x, y);
	testwait(1200);
}

static void
termkey(int c)
{
	char *rows[3];
	int i, j, r, col, x, y;

	rows[0] = "qwertyuiop";
	rows[1] = "asdfghjkl";
	rows[2] = "zxcvbnm";
	r = -1;
	col = -1;
	for(i = 0; i < 3; i++)
		for(j = 0; rows[i][j] != 0; j++)
			if(rows[i][j] == c){
				r = i;
				col = j + (i == 2 ? 1 : 0);	/* line 2 starts at shift */
			}
	if(c == '\001'){			/* 123/abc (2 teclas) */
		x = 48;
		y = 184;
	}else if(c == ' '){			/* espaco (5 teclas) */
		x = 181;
		y = 184;
	}else if(c == '.'){
		x = 10 + 7*38 + 19;
		y = 184;
	}else if(c == '/'){			/* camada 123, linha 1 col 1 */
		x = 10 + 38 + 19;
		y = 72 + 32 + 16;
	}else if(c == '\n'){			/* retorno (2 teclas) */
		x = 10 + 8*38 + 38;
		y = 184;
	}else if(r >= 0){
		x = 10 + col*38 + 19;
		y = 72 + r*32 + 16;
	}else
		return;
	termkeyat(x, y);
}

static void
termtype(char *s)
{
	int i, layer;

	layer = 0;
	for(i = 0; s[i] != 0; i++){
		if(s[i] == '/'){
			if(layer == 0){
				termkey('\001');
				layer = 1;
			}
			termkey('/');
			if(layer == 1){
				termkey('\001');
				layer = 0;
			}
		}else
			termkey(s[i]);
	}
}

static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest5: pestana 08 (terminal) em (373,228)\n");
	testtap(373, 228);
	testwait(1500);

	print("mesatest5: tap no campo (150,52) -> teclado\n");
	testtap(150, 52);
	testwait(800);
	testdump("term-teclado");

	print("mesatest5: digitando echo oi + retorno\n");
	termtype("echo oi");
	termkey('\n');
	testdump("term-echo");

	print("mesatest5: cat /dev/time\n");
	testtap(150, 52);
	testwait(800);
	termtype("cat /dev/time");
	termkey('\n');
	testdump("term-time");

	print("mesatest5: ls /dis (enche a saida)\n");
	testtap(150, 52);
	testwait(800);
	termtype("ls /dis");
	termkey('\n');
	testdump("term-ls");

	print("mesatest5: ↑ no historico (332,52)\n");
	testtap(332, 52);
	testdump("term-hist");

	print("mesatest5: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 6
/*
 * UART script (QEMU ONLY): opens card 08 and leaves the field alone --
 * lines arrive through QEMU's stdin, become runes in /dev/keyboard (the
 * same kbdq as the virtual keyboard) and Enter executes.  Then a downward
 * swipe scrolls the output (`ls /dis` goes past 9 lines).
 *
 *   (sleep 45; printf 'ls /dis\n'; sleep 10; printf 'cat /dev/time\n') |
 *       ./scripts/runqemu.sh out/term-uart.bin 300
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest6: pestana 08 (terminal) em (373,228)\n");
	testtap(373, 228);
	print("mesatest6: UART livre por 60 s (tecle ls /dis + enter)\n");
	testwait(60000);
	testdump("term-uart");

	print("mesatest6: swipe para baixo na saida -> ↑6\n");
	testswipe(200, 100, 200, 170);
	testdump("term-scroll");

	print("mesatest6: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 2
/*
 * Short variant (QEMU ONLY) for the gestures that do not fit in the
 * script with screenshots: bottom edge ↑ (keyboard), horizontal swipe on
 * the table and tap on a tab with no panel in the mosaic (04).
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest2: borda inferior up -> teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(800);
	print("mesatest2: swipe horizontal na mesa (300,100)->(100,100)\n");
	testswipe(300, 100, 100, 100);
	testwait(800);
	print("mesatest2: tap pestana 04 (228,228)\n");
	testtap(221, 228);
	testwait(800);
	print("mesatest2: tap mesa (40,228)\n");
	testtap(40, 228);
	print("mesatest2: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 7
/*
 * Performance session variant (QEMU ONLY): switching cards, which is what
 * silicon reports as "takes forever".  Tap tab 02, 03 and back to the
 * table, with a framebuffer dump after each -- the log shows Mesa's
 * compose/commit and the epd's `part=`/`total=` for each step, and the PNG
 * checks the drawing.
 *
 * (It was MESATEST=5 in the performance session copy; in this tree 5 is
 * the card 08/terminal script, which came later -- hence 7.)
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=7
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(9000);
	print("mesatest5: tap pestana 02 (148,228)\n");
	testtap(148, 228);
	testdump("ficha02");
	print("mesatest5: tap pestana 03 (188,228)\n");
	testtap(188, 228);
	testdump("ficha03");
	print("mesatest5: volta para a mesa (12,228)\n");
	testtap(12, 228);
	testdump("mesa");
	print("mesatest5: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 8
/*
 * Card 06 (SISTEMA) script, QEMU ONLY: opens the card, checks sound off
 * at boot, taps row 0 (the whole 384x32 target) and goes back -- the
 * `mesa: som ...` in the log is the toggle.  The dump shows the box filled
 * (on) and the "ligado" output.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=8
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest8: tap pestana 06 (297,228)\n");
	testtap(297, 228);
	testdump("ficha06-off");
	print("mesatest8: tap na linha 0 (100,52) -> som\n");
	testtap(100, 52);
	testdump("ficha06-on");
	print("mesatest8: tap de novo -> som desligado\n");
	testtap(100, 52);
	testdump("ficha06-off2");
	print("mesatest8: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 9
/*
 * Round 83 script, QEMU ONLY: the 1-refresh tap (tab), card 09 "energia"
 * through the battery icon, the 3 profiles and back to the table.  It is
 * for counting the `epd: r#N' of each tap and for the dumps.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=9 BQTEST=1
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest9: dump da mesa (home)\n");
	testdump("home");
	print("mesatest9: tap pestana 06 (295,228) -- 1 refresh?\n");
	testtap(295, 228);
	testdump("energia-ficha06");
	print("mesatest9: tap no icone da bateria (376,16)\n");
	testtap(376, 16);
	testdump("energia-ficha09");
	print("mesatest9: tap em eco (270,182)\n");
	testtap(270, 182);
	testdump("energia-eco");
	print("mesatest9: volta para a mesa (40,228)\n");
	testtap(40, 228);
	testdump("energia-mesa");
	print("mesatest9: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 10
/*
 * Round 83, part 2, QEMU ONLY: card 02 (live log with throttle/coalescing)
 * and card 08 (terminal + keyboard).  Counts the `epd: r#N' and the
 * `mesa: log +N linha(s) -> 1 refresh'.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=10
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest10: pestana 02 (log) -- auto-tail\n");
	testtap(143, 228);
	testdump("log-vivo");
	print("mesatest10: pestana 08 (terminal)\n");
	testtap(371, 228);
	testdump("term-vazio");
	print("mesatest10: tap no campo (100,52) -- teclado\n");
	testtap(100, 52);
	testdump("term-teclado");
	print("mesatest10: tap na tecla 0,0 (29,90)\n");
	testtap(29, 90);
	testdump("term-tecla");
	print("mesatest10: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 11
/*
 * Round 85 script, QEMU ONLY: the tree (palm) on the ruler, card 06 by
 * tab, energy THROUGH THE ICON (the card no longer has a tab), card 03
 * with a note saved in /data/notas and back through the tree.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=11 BQTEST=1
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	/* wait for the first two read batches (10 s + 30 s) */
	testwait(20000);
	print("mesatest11: dump da mesa (home, dado real)\n");
	testdump("home");
	print("mesatest11: tap na arvore (16,16) -- na mesa nao ha' refresh\n");
	testtap(16, 16);
	testwait(1500);
	print("mesatest11: icone da bateria (376,16) -> energia\n");
	testtap(376, 16);
	testdump("energia");
	print("mesatest11: pestana 03 (181,228) -> anotacoes\n");
	testtap(181, 228);
	testwait(1200);
	print("mesatest11: campo (100,52) -> teclado, digita oi + retorno\n");
	testtap(100, 52);
	testwait(1200);
	testtap(333, 90);		/* o */
	testwait(800);
	testtap(295, 90);		/* i */
	testwait(800);
	testtap(371, 198);		/* return: saves the note in /data/notas */
	testdump("anotacoes-nota");
	print("mesatest11: volta pela arvore (16,16)\n");
	testtap(16, 16);
	testdump("mesa-volta");
	print("mesatest11: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#else
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest: roteiro sintetico (tap/swipe) -- Mesa\n");
	print("mesatest: dump home\n");
	testdump("home");

	print("mesatest: tap ficha 01 (100,100)\n");
	testtap(100, 100);
	testdump("ficha01");

	print("mesatest: tap pestana 02 (148,228)\n");
	testtap(145, 228);
	testdump("ficha02");

	print("mesatest: swipe vertical no log (200,80)->(200,180)\n");
	testswipe(200, 80, 200, 180);
	testdump("log-scroll");

	print("mesatest: tap mesa (40,228)\n");
	testtap(40, 228);
	testdump("mesa");

	print("mesatest: tap pestana 03 (188,228)\n");
	testtap(183, 228);
	testdump("ficha03");

	print("mesatest: swipe horizontal (300,110)->(100,110)\n");
	testswipe(300, 110, 100, 110);
	testdump("ficha04");

	print("mesatest: tap pestana 07 (348,228)\n");
	testtap(335, 228);
	testdump("ficha07");

	print("mesatest: tap mesa (40,228) fim\n");
	testtap(40, 228);
	testdump("mesa2");
	print("mesatest: roteiro terminou\n");
	for(;;){
		delay(100);
		sched();
	}
}
#endif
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
	print("bind c=%d p=%d s=%d e=%d i=%d m=%d S=%d B=%d t=%d\n",
		kbind("#c", "/dev", MREPL), kbind("#p", "/prog", MREPL),
		kbind("#s", "/chan", MREPL), kbind("#e", "/env", MREPL),
		kbind("#i", "/dev", MAFTER), kbind("#m", "/dev", MAFTER),
		kbind("#S", "/dev", MAFTER), kbind("#B", "/dev", MAFTER),
		kbind("#t", "/dev", MAFTER));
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
#ifdef MESATEST
	kproc("mesatest", mesatestkproc, nil, 0);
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
	disinit(INITMOD);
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
