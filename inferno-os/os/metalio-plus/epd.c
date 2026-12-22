/*
 * The e-paper panel of the Plus: E0470A14, parallel, no controller.
 *
 * Each scan sends every line of the panel 2 bits a pixel, and a pixel
 * takes some 18 scans in one direction to go from black to white or back.
 * The LCD peripheral makes the source signals (data, XCL, XLE, XSTL) by
 * itself from lines in PSRAM; the RMT makes the gate clock (CKV), a pulse
 * a line; the interrupt at the end of a scan starts the next one.
 *
 * The signals and their times are those of the maker's firmware and the
 * registers those of ESP-IDF.  NOT YET RUN ON A PANEL: see
 * docs/metalio-plus.md for what is and is not tested.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "board.h"
#include "epd.h"

#define	LCD(o)		REG32(0x20396000+(o))
#define	RMT(o)		REG32(0x20355000+(o))
#define	RMTCH1(n)	REG32(0x203558C0+4*(n))	/* its symbols */
#define	DMA(o)		REG32(0x20348000+(o))	/* AXI DMA, out channel 0 */
#define	MEMPOWER(o)	REG32(0x20586000+(o))

enum {
	/* a line, in clocks of 20 MHz: 17 us */
	Hsync		= 8,			/* XLE */
	Hback		= 4,
	Hactive		= Lbytes,
	Htotal		= 340,
	Lineus		= Htotal/20,
	Vtail		= 3,
	/* CKV, in ticks of 100 ns: high while the line's data goes by */
	Ckvhigh		= 159,
	Ckvlow		= Lineus*10 - Ckvhigh,	/* the panel wants 1 us or more */

	/* LCD registers */
	Lclock		= 0x00,
	Luser		= 0x14,
	  Lupdate	= 1<<21,
	  Lstart	= 1<<27,
	  Lreset	= 1<<28,
	  Lrun		= 1<<24 | 1<<13,	/* data phase, always on */
	Lmisc		= 0x18,
	  Lfiforeset	= 1<<27,
	  Lrgb		= 1<<26 | 1<<3,		/* RGB mode, blank lines */
	Lvert		= 0x1C,
	Lhoriz		= 0x20,
	Lblank		= 0x24,
	Lctl		= 0x28,
	Lbuffer		= 0x3C,
	Lintena		= 0x64,
	Lintst		= 0x6C,
	Lintclr		= 0x70,
	  Ivsync	= 1<<0,
	  Iunderrun	= 1<<4,

	/* RMT, channel 1 */
	Rsys		= 0xC0,
	Rconf		= 0x24,
	  Rstart	= 1<<0,
	  Rrewind	= 1<<1 | 1<<2,
	  Rloop		= 1<<3,
	  Ridlelow	= 1<<6,
	  Rupdate	= 1<<24,
	Rlimit		= 0xA4,
	  Rcount	= 1<<19,		/* count loops, and stop */
	  Rcountreset	= 1<<20,
	  Rautostop	= 1<<21,

	/* DMA */
	Dintclr		= 0x144,
	Dconf		= 0x148,
	  Dreset	= 1<<0,
	  Dburst	= 1<<10 | 3<<5,		/* 64 bytes, and of descriptors */
	Dlink		= 0x158,
	  Dstop		= 1<<0,
	  Dstart	= 1<<1,
	Ddesc		= 0x15C,
	Dperiph		= 0x17C,		/* 0 is the LCD */
	Dmisc		= 0x2A8,
	Dmax		= 4032,			/* bytes a descriptor, whole bursts */

	Nscan		= 18,		/* drive: 18 scans of 11.8 ms, at 25 C */
	Nrest		= 2,		/* and two with every pixel left alone */

	Quietms		= 60,		/* without drawing before an update */
	Maxwaitms	= 400,		/* drawing that never stops */
	Offms		= 3000,		/* idle before the supplies go down */
	Ncleanafter	= 40,		/* updates that earn a clean, when idle */
};

typedef struct Desc Desc;
struct Desc
{
	ulong	ctl;			/* size, length, end, owner */
	ulong	buf;
	Desc	*next;
	ulong	pad;
};

#define	NDESC	((Lbytes*Lines + Dmax-1)/Dmax)

static Desc	desc[NDESC] __attribute__((aligned(16)));	/* in SRAM */
static uchar	*lines;			/* what is scanned */
static uchar	*now;			/* the glass, bit planes (epdimg.c) */
static uchar	*want;
static int	epdok;

static struct {
	Rendez	r;
	int	left;			/* scans to go */
	ulong	underrun;
} scan;

static struct {
	Lock	l;
	Rendez	r;
	int	set;
	int	box[4];			/* of the panel: x0 y0 x1 y1 */
	uvlong	first, last;		/* us */
} dirty;

/*
 * One scan.  The gate starts with SPV low across a CKV edge and needs two
 * more lines before the data of the first one, so CKV runs ahead of the LCD.
 * Some 50 us, at interrupt level.
 */
static void
startscan(void)
{
	LCD(Luser) = Lrun | Lupdate;
	LCD(Lmisc) = Lrgb | Lfiforeset;
	LCD(Lintclr) = Ivsync | Iunderrun;
	DMA(Dconf) = Dburst | Dreset;
	DMA(Dconf) = Dburst;
	DMA(Dintclr) = ~0;
	DMA(Ddesc) = (ulong)desc;
	DMA(Dlink) = Dstart;

	RMT(Rconf) |= Rrewind;
	RMT(Rconf) &= ~Rrewind;
	RMT(Rlimit) |= Rcountreset;
	RMT(Rlimit) &= ~Rcountreset;

	gpioset(BOARD_EPD_SPV, 0);
	RMT(Rconf) |= Rstart | Rupdate;
	microdelay(Lineus);
	gpioset(BOARD_EPD_SPV, 1);
	microdelay(Lineus + Ckvhigh/10);
	LCD(Luser) = Lrun | Lupdate;
	LCD(Luser) = Lrun | Lstart;
}

static void
scanintr(void)
{
	ulong st;

	st = LCD(Lintst);
	LCD(Lintclr) = st;
	if(st & Iunderrun)
		scan.underrun++;
	if((st & Ivsync) == 0 || scan.left == 0)
		return;
	if(--scan.left > 0){
		startscan();
		return;
	}
	LCD(Luser) = Lrun | Lupdate;
	DMA(Dlink) = Dstop;
	wakeup(&scan.r);
}

static int
scandone(void *a)
{
	USED(a);
	return scan.left == 0;
}

/* scan the lines n times, back to back */
static int
scanlines(int n)
{
	int s;

	dcachewb(lines, Lbytes*Lines);
	s = splhi();
	scan.left = n;
	startscan();
	splx(s);
	tsleep(&scan.r, scandone, nil, 100 + n*20);
	s = splhi();
	n = scan.left;
	scan.left = 0;
	splx(s);
	if(n != 0){
		LCD(Luser) = Lrun | Lupdate;
		DMA(Dlink) = Dstop;
		print("epd: the scan stopped, %d to go\n", n);
		return -1;
	}
	return 0;
}

static void
lcdinit(void)
{
	int i, n;
	uchar *p;

	/* the memories inside the three, out of low power */
	MEMPOWER(0x264) = 1<<3 | 2;
	MEMPOWER(0x214) = 1<<3 | 2;
	MEMPOWER(0x204) = 1<<3 | 2;

	/* LCD: 160 MHz / 2 / 4, 8 bits, RGB mode */
	CLKRST(0x14C) |= 1<<2 | 1<<0;
	CLKRST(0x154) = 1<<2 | 1<<0;
	CLKRST(0x14C) |= 1<<3 | 1<<1;		/* reset */
	CLKRST(0x14C) &= ~(1<<3 | 1<<1);
	CLKRST(0x150) = (2-1)<<3 | 1<<2 | 1<<0;
	/* this gate and second divider are not in ESP-IDF; the maker found
	 * the clock slow by 4 without them */
	LCD(Lclock) = 1UL<<31 | 2<<29 | 1<<9 | (4-1);
	LCD(Luser) = Lrun | Lreset;
	LCD(Lbuffer) = 1;
	LCD(Lmisc) = Lrgb;
	/* blank lines at the end: the interrupt has to find CKV finished */
	LCD(Lvert) = (1+Lines+Vtail - 1)<<16 | (Lines-1);
	LCD(Lhoriz) = (Htotal-1)<<16 | 0 | (Hactive-1);
	LCD(Lblank) = 0<<16 | (Hsync+Hback-1);
	LCD(Lctl) = 1<<24 | (Hsync-1)<<16 | 3<<10;	/* XLE at clock 1; XSTL rests high */
	LCD(Lintena) = Ivsync | Iunderrun;
	intrenable(Srclcd, scanintr);

	/* AXI DMA */
	CLKRST(0x78) |= 1<<0;
	DMA(Dmisc) |= 1<<4;			/* clock of its registers */
	DMA(Dperiph) = 0;
	p = lines;
	for(i = 0; i < NDESC; i++){
		n = lines + Lbytes*Lines - p;
		if(n > Dmax)
			n = Dmax;
		desc[i].ctl = 1UL<<31 | (i == NDESC-1)<<30 | n<<12 | n;
		desc[i].buf = (ulong)p;
		desc[i].next = i == NDESC-1 ? nil : &desc[i+1];
		p += n;
	}

	/* RMT: 80 MHz / 8, one symbol repeated */
	CLKRST(0x188) |= 5<<8;			/* 80 MHz */
	CLKRST(0xBC) = 1<<22 | 1<<5 | 2<<3 | 1<<0;
	RMT(Rsys) |= 1;				/* symbols by address */
	RMTCH1(0) = Ckvlow<<16 | 1<<15 | Ckvhigh;
	RMTCH1(1) = 0;
	RMT(Rconf) = 8<<8 | 1<<16 | Ridlelow | Rloop;
	RMT(Rlimit) = Rautostop | Rcount | (Lines+5)<<9 | 0x80;

	for(i = 0; i < 8; i++)
		gpiofunc(BOARD_EPD_D0+i, 3);
	gpioout(BOARD_EPD_XCL, Siglcdpclk);
	gpioout(BOARD_EPD_XLE, Siglcdhsync);
	gpioout(BOARD_EPD_XSTL, Siglcdde);
	gpioout(BOARD_EPD_CKV, Sigrmtout1);
}

static int
poweron(void)
{
	idlepanel(1);
	if(epdpoweron() < 0){
		idlepanel(0);
		return -1;
	}
	gpioset(BOARD_EPD_XOE, 1);
	gpioset(BOARD_EPD_MODE, 1);
	return 0;
}

static void
suppliesoff(void)
{
	gpioset(BOARD_EPD_XOE, 0);
	gpioset(BOARD_EPD_MODE, 0);
	microdelay(12);
	epdpoweroff();
	idlepanel(0);
}

/* take the glass to the plane p */
static int
drive(uchar *p)
{
	if(epddrive(lines, now, p) == 0)
		return 0;
	/* cut short, the glass is somewhere between the two */
	if(scanlines(Nscan) < 0)
		return -1;
	memmove(now, p, Prow*Ph);
	memset(lines, 0, Lbytes*Lines);
	return scanlines(Nrest);
}

/* there and back: every pixel is driven both ways, for as long */
static int
clean(void)
{
	int i;

	for(i = 0; i < Prow*Ph; i++)
		want[i] = ~now[i];
	if(drive(want) < 0)
		return -1;
	for(i = 0; i < Prow*Ph; i++)
		want[i] = ~now[i];
	return drive(want);
}

/* whatever is on the glass, to white */
static int
wipe(void)
{
	memset(now, 0xFF, Prow*Ph);
	memset(want, 0, Prow*Ph);
	if(drive(want) < 0)
		return -1;
	memset(want, 0xFF, Prow*Ph);
	if(drive(want) < 0)
		return -1;
	return clean();
}

/* flushmemscreen: the box, in panel pixels, has new contents */
void
epddirty(int x0, int y0, int x1, int y1)
{
	int *b;

	if(!epdok || x0 >= x1 || y0 >= y1)
		return;
	b = dirty.box;
	lock(&dirty.l);
	dirty.last = machus();
	if(!dirty.set){
		dirty.set = 1;
		dirty.first = dirty.last;
		b[0] = x0;
		b[1] = y0;
		b[2] = x1;
		b[3] = y1;
	}else{
		if(x0 < b[0])
			b[0] = x0;
		if(y0 < b[1])
			b[1] = y0;
		if(x1 > b[2])
			b[2] = x1;
		if(y1 > b[3])
			b[3] = y1;
	}
	unlock(&dirty.l);
	wakeup(&dirty.r);
}

static struct {
	Rendez	r;
	int	set;
	int	done;
} stopped;

static int
isdirty(void *a)
{
	USED(a);
	return dirty.set || stopped.set;
}

static int
ishalted(void *a)
{
	USED(a);
	return stopped.done;
}

static int
isresumed(void *a)
{
	USED(a);
	return !stopped.set;
}

/* leave the panel white and without supplies, until epdresume */
void
epdhalt(void)
{
	if(!epdok)
		return;
	stopped.done = 0;
	stopped.set = 1;
	wakeup(&dirty.r);
	tsleep(&stopped.r, ishalted, nil, 15000);
}

void
epdresume(void)
{
	if(!epdok)
		return;
	stopped.set = 0;
	wakeup(&dirty.r);
	epddirty(0, 0, Pw, Ph);
}

static void
update(int *box)
{
	uchar *fb;
	int w, h, stride;

	fb = screenfb(&w, &h, &stride);
	if(fb == nil)
		return;
	memmove(want, now, Prow*Ph);
	epdwant(want, fb, w, h, stride, box);
}

/*
 * The panel's process.  A program draws one action in many operations, so
 * an update waits for a pause in the drawing and shows it all at once.
 */
static void
epdproc(void *a)
{
	int on, known, nupdate, box[4];
	uvlong t;
	ulong n;

	USED(a);
	on = 0;
	known = 0;
	nupdate = 0;
	n = 0;
	for(;;){
		if(!on)
			sleep(&dirty.r, isdirty, nil);
		else
			tsleep(&dirty.r, isdirty, nil, Offms);
		if(stopped.set){
			if(on || poweron() == 0){
				memset(want, 0xFF, Prow*Ph);
				known = (known ? drive(want) : wipe()) == 0;
				suppliesoff();
				if(known)
					print("epd: white\n");
			}
			on = 0;
			stopped.done = 1;
			wakeup(&stopped.r);
			while(!isresumed(nil))		/* drawing wakes it too */
				sleep(&dirty.r, isresumed, nil);
			continue;
		}
		if(!dirty.set){
			if(nupdate >= Ncleanafter){
				known = clean() == 0;
				nupdate = 0;
			}
			suppliesoff();
			on = 0;
			continue;
		}
		if(!on){
			if(poweron() < 0){
				tsleep(&up->sleep, return0, nil, 5000);
				continue;	/* still dirty */
			}
			on = 1;
		}
		for(;;){
			t = machus();
			if(t - dirty.last >= Quietms*1000 || t - dirty.first >= Maxwaitms*1000)
				break;
			tsleep(&up->sleep, return0, nil, 10);
		}
		lock(&dirty.l);
		memmove(box, dirty.box, sizeof box);
		dirty.set = 0;
		unlock(&dirty.l);
		if(!known){
			if(wipe() < 0)
				continue;
			known = 1;
			box[0] = box[1] = 0;
			box[2] = Pw;
			box[3] = Ph;
		}
		t = machus();
		update(box);
		if(drive(want) < 0)
			known = 0;
		nupdate++;
		if(n++ < 3 || scan.underrun != 0){
			print("epd: update %lud: %d,%d %d,%d in %lud ms, %lud underruns\n",
				n, box[0], box[1], box[2], box[3],
				(ulong)(machus()-t)/1000, scan.underrun);
			scan.underrun = 0;
		}
	}
}

void
epdinit(void)
{
	/* outputs off until there is power */
	gpioset(BOARD_EPD_XOE, 0);
	gpioout(BOARD_EPD_XOE, Siggpio);
	gpioset(BOARD_EPD_MODE, 0);
	gpioout(BOARD_EPD_MODE, Siggpio);
	gpioset(BOARD_EPD_BORDER, 0);
	gpioout(BOARD_EPD_BORDER, Siggpio);
	gpioset(BOARD_EPD_SPV, 1);
	gpioout(BOARD_EPD_SPV, Siggpio);

	if(conf.topofmem < PSRAMBASE){
		print("epd: no PSRAM for its images: the panel stays off\n");
		return;
	}
	lines = xspanalloc(Lbytes*Lines, 64, 0);
	now = xalloc(Prow*Ph);
	want = xalloc(Prow*Ph);
	if(now == nil || want == nil){
		print("epd: no memory\n");
		return;
	}
	lcdinit();
	epdok = 1;
	kproc("epd", epdproc, nil, 0);
}
