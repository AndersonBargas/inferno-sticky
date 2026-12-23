/*
 * ESP32-S31: watchdogs, console, tick, interrupts and the flash window.
 * Register addresses are those of ESP-IDF's soc/esp32s31 (v6.1).
 *
 * NOT YET RUN ON A CHIP, only on Espressif's emulator (docs/riscv.md).
 * One core.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"

/* USB Serial/JTAG, the USB-C port */
#define	USBEP1		REG32(0x20391000)
#define	USBEP1CONF	REG32(0x20391004)
/* UART0, as the bootloader left it (115200) */
#define	UARTFIFO	REG32(0x2038A000)
#define	UARTSTATUS	REG32(0x2038A01C)
/* SYSTIMER: 16 MHz from the crystal */
#define	SYSTIMER(o)	REG32(0x20399000+(o))
#define	SYSTCLKCTL	REG32(0x20587120)
/* watchdogs */
#define	TIMG0(o)	REG32(0x20580000+(o))
#define	TIMG1(o)	REG32(0x20581000+(o))
#define	RTCWDT(o)	REG32(0x20801000+(o))
/* interrupt matrix of core 0, and its CLIC */
#define	INTRMAP(src)	REG32(0x20585000+4*(src))
#define	CLICCTL(n)	REG32(0x10801000+4*(n))
#define	TRNGDATA	REG32(0x20814048)
/* flash MMU */
#define	MMUCONTENT	REG32(0x2050037C)
#define	MMUINDEX	REG32(0x20500380)

enum {
	/* USBEP1CONF */
	Uwrdone		= 1<<0,
	Uinfree		= 1<<1,
	Uoutavail	= 1<<2,
	Usbwait		= 50000,	/* us for the host to take a packet */

	/* SYSTIMER registers and bits */
	Stconf		= 0x00,
	  Stclken	= 1<<31,
	  Stunit0	= 1<<30,
	  Sttarget0	= 1<<24,
	Stop0		= 0x04,
	  Stupdate	= 1<<30,
	  Stvalid	= 1<<29,
	Sttarget0conf	= 0x34,
	  Stperiodic	= 1<<30,
	Stval0hi	= 0x40,
	Stval0lo	= 0x44,
	Stcomp0load	= 0x50,
	Stintena	= 0x64,
	Stintclr	= 0x6C,
	STMHZ		= 16,

	Wdtkey		= 0x50D83AA1,
	Intclock	= 16+1,		/* CLIC line; 0-15 are the core's own */
	/* level 1 of 7 (3 bits, the rest ones), machine mode, level
	 * triggered, through mtvec, enabled */
	Clicon		= 0x3FUL<<24 | 3<<22 | 1<<8,
	Mmuvalid	= 1<<12,

	Clksrc		= 3,		/* 0 crystal, 1 PLL */
	Clkdiv		= 0xFFFFFF,	/* all the fields; 0 is by one */

	Partoff		= 0x8000,	/* partition table in the flash */
	Partmagic	= 0x50AA,
};

/*
 * What the IDF second stage bootloader checks at the start of the first
 * segment (esp_app_desc_t, 256 bytes).
 */
typedef struct Appdesc Appdesc;
struct Appdesc
{
	ulong	magic;
	ulong	secver;
	ulong	reserved1[2];
	char	version[32];
	char	project[32];
	char	time[16];
	char	date[16];
	char	idfver[32];
	uchar	sha256[32];
	ushort	minefuse;		/* eFuse block revisions, x100 */
	ushort	maxefuse;
	uchar	mmupage;		/* log2 of the MMU page, 0 = default */
	uchar	reserved3[3];
	ulong	reserved2[18];
};

__attribute__((section(".app_desc"), used))
static const Appdesc appdesc = {
	.magic = 0xABCD5432,
	.version = "inferno-esp32s31",
	.project = "inferno",
	.idfver = "v6.1",
	.maxefuse = 0xffff,
	.mmupage = 16,
};
typedef char appdesccheck[sizeof(Appdesc) == 256 ? 1 : -1];

char	machname[] = "esp32s31";
static ulong	psramlen;
static int	usbdead;		/* nobody reads the USB port */

extern	char	_end[];
extern	ulong	psraminit(void);	/* psram.c */
extern	char	*psramstatus;
extern	void	romsoftwarereset(void);	/* linker.ld */

void
machearly(void)
{
	/* the bootloader leaves two armed */
	RTCWDT(0x18) = Wdtkey;
	RTCWDT(0x00) = 0;
	RTCWDT(0x18) = 0;
	TIMG0(0x64) = Wdtkey;
	TIMG0(0x48) = 0;
	TIMG0(0x64) = 0;

	/* the time base, before anything asks for a delay */
	SYSTCLKCTL |= 1<<4 | 1<<0;
	SYSTIMER(Stconf) |= Stclken|Stunit0;

	/*
	 * Bus errors are imprecise by default; MHINT.SBE makes them stop at
	 * the instruction, which the nil reference of trap.c needs.  The
	 * bootloader's PMA table already forbids the bottom and the top of
	 * the address space.
	 */
	__asm__ __volatile__(
		"fence\n\t"
		"csrs 0x7C5, %0" :: "r"(1<<20));
	/* CLIC: every level above 0 gets in (mintthresh) */
	__asm__ __volatile__("csrw 0x347, zero");
}

void
machinit(void)
{
	print("psram: %lud MB, %s\n", psramlen/(1024*1024), psramstatus);
}

/* the SRAM, and the PSRAM if there is one that works */
void
machmem(Conf *c)
{
	psramlen = psraminit();
	c->base0 = PSRAMBASE;
	c->npage0 = psramlen/BY2PG;
	c->base1 = PGROUND((ulong)_end);
	c->npage1 = (SRAMTOP - c->base1)/BY2PG;
	c->topofmem = psramlen ? PSRAMBASE+psramlen : SRAMTOP;
}

/* wait for room in the USB FIFO, but not for a host that is not there */
static int
usbroom(void)
{
	uvlong t;

	if(USBEP1CONF & Uinfree){
		usbdead = 0;
		return 1;
	}
	if(usbdead)
		return 0;
	USBEP1CONF = Uwrdone;
	t = machus();
	while((USBEP1CONF & Uinfree) == 0)
		if(machus() - t > Usbwait){
			usbdead = 1;
			return 0;
		}
	return 1;
}

/* both ports: USB for people, UART0 for a probe on its pads */
void
machputc(int c)
{
	if(usbroom())
		USBEP1 = c & 0xff;
	while((UARTSTATUS>>16 & 0xff) >= 120)
		;
	UARTFIFO = c & 0xff;
}

void
machflush(void)
{
	USBEP1CONF = Uwrdone;
}

int
machgetc(void)
{
	if(USBEP1CONF & Uoutavail)
		return USBEP1 & 0xff;
	if(UARTSTATUS & 0xff)
		return UARTFIFO & 0xff;
	return -1;
}

uvlong
machus(void)
{
	ulong hi, lo;
	int s;

	s = splhi();			/* one snapshot at a time */
	SYSTIMER(Stop0) = Stupdate;
	while((SYSTIMER(Stop0) & Stvalid) == 0)
		;
	lo = SYSTIMER(Stval0lo);
	hi = SYSTIMER(Stval0hi) & 0xfffff;
	splx(s);
	return ((uvlong)hi<<32 | lo)/STMHZ;
}

void
machtimerinit(void)
{
	SYSTIMER(Stconf) &= ~Sttarget0;
	SYSTIMER(Sttarget0conf) = STMHZ*1000000/HZ;	/* on unit 0 */
	SYSTIMER(Stcomp0load) = 1;
	SYSTIMER(Sttarget0conf) |= Stperiodic;
	SYSTIMER(Stintclr) = 1;
	SYSTIMER(Stintena) |= 1;
	SYSTIMER(Stconf) |= Sttarget0;

	INTRMAP(Srcsystimer0) = Intclock;
	CLICCTL(Intclock) = Clicon;
}

/* the CLIC lines after the clock's: one handler each */
static void	(*intrfn[4])(void);

/* call f, at interrupt level, while source src of the matrix is active */
void
intrenable(int src, void (*f)(void))
{
	int i;

	for(i = 0; i < nelem(intrfn); i++)
		if(intrfn[i] == nil){
			intrfn[i] = f;
			INTRMAP(src) = Intclock+1+i;
			CLICCTL(Intclock+1+i) = Clicon;
			return;
		}
	panic("intrenable: source %d", src);
}

int
machintr(ulong cause)
{
	ulong n;

	n = (cause & 0xfff) - Intclock;
	if(n == 0){
		SYSTIMER(Stintclr) = 1;
		return MIclock;
	}
	if(n-1 >= nelem(intrfn) || intrfn[n-1] == nil)
		return MInone;
	intrfn[n-1]();
	return MIother;
}

/* CRC of the noise source: true random only with the radio or ADC on */
ulong
machrandom(void)
{
	return TRNGDATA;
}

/*
 * The CPU and the buses at 40 MHz, from the crystal, or as the bootloader
 * left them: 80 MHz, from the 320 MHz PLL, which stays on.  Nothing here
 * goes faster than it did: that may need more voltage.  The time, the I2C,
 * the panel and the PSRAM have clocks of their own.
 */
void
cpuslow(int slow)
{
	static ulong was[5];
	static int isslow;
	int i;

	if(slow == isslow)
		return;
	isslow = slow;
	if(slow)
		for(i = 0; i < nelem(was); i++)
			was[i] = CLKRST(4*i);
	/* dividers of the CPU, memory, system and peripherals; the source */
	for(i = 1; i < nelem(was); i++)
		CLKRST(4*i) = slow ? CLKRST(4*i) & ~Clkdiv : was[i];
	CLKRST(0) = slow ? CLKRST(0) & ~Clksrc : was[0];
	CLKRST(0x14) |= 1;		/* all at once */
	while(CLKRST(0x14) & 1)
		;
}

int
cpumhz(void)
{
	static uchar src[] = {40, 0, 0, 240};
	int f;

	f = CLKRST(0) & Clksrc;
	return (f == 1 ? 320 : src[f])/((CLKRST(4) & 0xFF) + 1);
}

void
machreboot(void)
{
	romsoftwarereset();
}

/*
 * Map len bytes of flash at va, which nothing used since the bootloader
 * emptied the table: the cache has no line of it to drop.
 */
static void
flashmap(ulong va, ulong pa, ulong len)
{
	ulong o;
	int s;

	s = splhi();
	for(o = 0; o < len; o += FLASHPG){
		MMUINDEX = (va+o - FLASHBASE)/FLASHPG;
		MMUCONTENT = (pa+o)/FLASHPG | Mmuvalid;
	}
	splx(s);
}

/* the partition called rootfs0 */
void*
machrootfs(ulong *len)
{
	uchar *p, *e;
	ulong off, size;

	flashmap(PARTADDR, 0, FLASHPG);
	p = (uchar*)PARTADDR + Partoff;
	for(e = p + 0xC00; p < e; p += 32){
		if((p[0] | p[1]<<8) != Partmagic)
			break;
		off = p[4] | p[5]<<8 | p[6]<<16 | (ulong)p[7]<<24;
		size = p[8] | p[9]<<8 | p[10]<<16 | (ulong)p[11]<<24;
		if(strncmp((char*)p+12, "rootfs0", 16) != 0)
			continue;
		if(off % FLASHPG != 0 || size > ROOTFSMAXLEN){
			print("rootfs0: bad offset or size: %#lux %#lux\n", off, size);
			return nil;
		}
		flashmap(ROOTFSADDR, off, size);
		*len = size;
		return (void*)ROOTFSADDR;
	}
	print("no rootfs0 in the partition table\n");
	return nil;
}
