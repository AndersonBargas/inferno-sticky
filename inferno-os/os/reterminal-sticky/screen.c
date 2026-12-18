/*
 * ESP32-S3 screen: framebuffer in RAM, 8 bpp GREY8 400x240 in QEMU.
 * On hardware it will be the 800x480 2bpp e-ink panel; flushmemscreen
 * copies to the panel (here it is a no-op).
 *
 * The framebuffer is ALLOCATED when the draw device is opened, not static
 * in .bss: 96 KB less .bss means 96 KB more pool.  In a console-only boot
 * (no Draw) it is never allocated.  On silicon, .bss and the pool compete
 * for the same 412 KB of D/IRAM (see mem.h), so this is money.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"
#include <draw.h>
#include <memdraw.h>
#include <memlayer.h>
#include "screen.h"

/*
 * Screen scale: the panel is BOARD_PANEL_W x BOARD_PANEL_H; at scale 2
 * (the default) the logical screen is half of that and the epd doubles
 * every pixel, at scale 1 it is the panel itself.  The scale can only
 * change before devdraw attaches the screen (the vt sets it at start
 * from /data/scale; changing it later is a reboot).
 */
int	scrscale = BOARD_PANEL_W/BOARD_SCREEN_W;
extern int	tknoblink;	/* libtk/utils.c */
static int	scrattached;

#define	W	(BOARD_PANEL_W/scrscale)
#define	H	(BOARD_PANEL_H/scrscale)

enum {
	/* 8 KB of slack after the pixels: protects the kernel globals from
	 * writes that run past the end of the screen (wm crash investigation). */
	SLACK = 8*1024,
};

static uchar *framebuf;

/* The framebuffer sits at a fixed address, outside the pool:
 *   - with PSRAM: 0x3C800000 (the 128 KB reserved before the pool);
 *   - without PSRAM: at the top of DRAM, just below the stack.
 * main.c subtracts that size from conf.npage1 only in the no-PSRAM case. */
ulong
screenmemsize(void)
{
	/* only used without PSRAM, where scale 1 does not fit */
	return PGROUND(BOARD_SCREEN_W*BOARD_SCREEN_H + SLACK);
}

/*
 * Set the scale (1 or 2).  -1: not a valid scale for this board (scale 1
 * needs the PSRAM framebuffer); -2: the screen is already attached.
 */
int
screensetscale(int s)
{
	if(s != 1 && s != 2)
		return -1;
	if(s == 1 && !psramok)
		return -1;
	if(s == scrscale)
		return 0;
	if(scrattached)
		return -2;
	scrscale = s;
	print("screen: scale %d (%dx%d)\n", s, W, H);
	return 0;
}

void
screeninit(void)
{
	if(framebuf != nil)
		return;
	if(psramok)
		framebuf = (uchar*)PSRAM_FB;
	else
		framebuf = (uchar*)(DRAM_TOP - KSTACK_RESERVE - screenmemsize());
	/*
	 * libmemlayer composites windows by writing straight to the screen image
	 * (memlhide/memlexpose) and tells nobody.  On a softscreen port that is
	 * only a display delay; here the framebuffer IS the panel, so the hook
	 * marks the epd immediately -- that was the "opening the Log does not
	 * show" bug (§61.8.1).
	 */
	memlscreenflush = flushmemscreen;
	/*
	 * A blinking Tk caret is a panel refresh every 500 ms for as long as
	 * a text widget has the focus (wm/sh, an entry): ~0.5 s of busy
	 * panel the next tap waits behind, and battery.  Keep it shown.
	 */
	tknoblink = 1;
}

uchar*
attachscreen(Rectangle *r, ulong *chan, int *d, int *width, int *softscreen)
{
	static int inited;

	if(!inited){
		inited = 1;
		memimageinit();		/* memopaque, memwhite, memblack, ... */
	}
	screeninit();
	scrattached = 1;
	memset(framebuf, 0xAA, W*H);	/* test mark */
	r->min = Pt(0, 0);
	r->max = Pt(W, H);
	*chan = GREY8;
	*d = 8;
	*width = (W*8/8 + 3)/4;	/* width in 32-bit words */
	*softscreen = 0;
	print("attachscreen: fb=%p r=[0 0][%d %d] chan=%lux depth=%d width=%d soft=%d\n",
		framebuf, W, H, *chan, *d, *width, *softscreen);
	return framebuf;
}

/*
 * Now the real e-ink panel (epd.c): we cannot copy 96 KB per draw to a
 * controller that takes ~1.2 s per refresh.  The flush only marks the
 * framebuffer dirty; the panel kproc waits for drawing to go quiet and
 * sends a single image.  With no panel (QEMU, probe failed) the mark is
 * harmless and the old behaviour continues.
 */
void
flushmemscreen(Rectangle r)
{
	static int nflush;

	if(++nflush <= 5 || (nflush % 200) == 0)
		print("flush#%d r=%R (e-ink)\n", nflush, r);
	epdmarkdirty(r.min.x, r.min.y, r.max.x, r.max.y);
}

/*
 * The GREY8 400x240 framebuffer is devdraw's; the panel driver reads it
 * through here to scale up to 800x480.  nil if Draw was never opened.
 */
uchar*
screenfb(int *w, int *h)
{
	*w = W;
	*h = H;
	return framebuf;
}

void
getcolor(ulong i, ulong *r, ulong *g, ulong *b)
{
	*r = *g = *b = i & 0xff;
}

int
setcolor(ulong i, ulong r, ulong g, ulong b)
{
	USED(i, r, g, b);
	return 1;
}

void
blankscreen(int i)
{
	USED(i);
}

void
cursorenable(void)
{
}

void
cursordisable(void)
{
}

/*
 * Dump the framebuffer over the console as RLE, for inspection/conversion
 * to PNG (scripts/fbdump2png.py).  The raw hex dump (96000 bytes -> 200 KB
 * of text) stalled the console at 115200; with RLE the grey background
 * and the flat areas become a few tokens.
 *
 *   FBSTART <w> <h>
 *   <n>x<hex> <n>x<hex> ...      (n in decimal, hex with 2 digits)
 *   FBEND
 *
 * There are two triggers: Ctrl-P on the console (uartpoll intercepts it
 * before the keyboard queue, see uart.c) and an automatic FBDUMPMS dump
 * after boot (kproc in main.c).
 */
#define RLEMAX 4096

/*
 * While the RLE is going out, `dumpquiet' cuts everybody else's console
 * (the kernel print() and the programs' fd 1, both in putstrn0): a
 * "mesa: refresh ..." or an "epd: r#..." in the middle of a token is not
 * just noise, it BREAKS the RLE (`60024842x00' instead of `6x00').  The
 * dump tokens go out through uartputs(), which does not go through
 * putstrn0.  It only applies during the dump (Ctrl-P/FBDUMPMS/test). --
 * see §77.
 */
int	dumpquiet;

static void
fbdumpraw(char *s, int n)
{
	uartputs(s, n);
}

void
fbdump(void)
{
	int i, n, col, distinct, aa;
	void (*savelog)(char*, int);
	uchar v;
	int seen[256];
	char tok[32];		/* "FBSTART 400 240\n" = 16; 16 truncated and glued the 1st line */

	if(framebuf == nil){
		print("fbdump: sem framebuffer (Draw nunca foi aberto)\n");
		return;
	}
	/*
	 * The dump is a test dump (Ctrl-P): it does not enter the /dev/log ring,
	 * otherwise (a) the ~100 KB of tokens push the 16 KB boot log out and
	 * (b) an open Log window would show the dump itself instead of the
	 * console.  The UART still sees everything.
	 */
	savelog = consolelogputs;
	consolelogputs = nil;
	beatquiet = 1;		/* not even the beat: line in the middle of the RLE */
	/* text summary: works as proof even without decoding the RLE */
	memset(seen, 0, sizeof seen);
	aa = 0;
	for(i = 0; i < W*H; i++){
		seen[framebuf[i]] = 1;
		if(framebuf[i] == 0xAA)
			aa++;
	}
	for(distinct = 0, i = 0; i < 256; i++)
		distinct += seen[i];
	print("fb: %dx%d chan=GREY8 valores=%d aa=%d/%d\n",
		W, H, distinct, aa, W*H);

	/*
	 * Close the console BEFORE FBSTART and let what is already in flight
	 * finish: a "kbd: ... teclado on" from another kproc entering in the
	 * middle of the header misaligns the whole RLE.  The delay is the time of
	 * a ~40-character print on the UART.
	 */
	dumpquiet = 1;
	delay(30);
	col = 0;
	snprint(tok, sizeof tok, "FBSTART %d %d\n", W, H);
	fbdumpraw(tok, strlen(tok));
	for(i = 0; i < W*H; i += n){
		v = framebuf[i];
		for(n = 1; i+n < W*H && n < RLEMAX && framebuf[i+n] == v; n++)
			;
		snprint(tok, sizeof tok, "%dx%.2ux ", n, v);
		fbdumpraw(tok, strlen(tok));
		col += 8;
		if(col > 64){
			fbdumpraw("\n", 1);
			col = 0;
		}
	}
	if(col != 0)
		fbdumpraw("\n", 1);
	fbdumpraw("FBEND\n", 6);
	dumpquiet = 0;
	consolelogputs = savelog;
	beatquiet = 0;
}
