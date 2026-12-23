/*
 * The screen devdraw draws on: GREY8 in PSRAM.  epd.c takes it to the
 * panel, BOARD_SCALE panel pixels to one of these.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include <draw.h>
#include <memdraw.h>
#include <memlayer.h>
#include "screen.h"
#include "board.h"
#include "epd.h"

enum {
#if BOARD_PORTRAIT
	W	= Ph/BOARD_SCALE,
	H	= Pw/BOARD_SCALE,
#else
	W	= Pw/BOARD_SCALE,
	H	= Ph/BOARD_SCALE,
#endif
	Stride	= (W+3) & ~3,
};

static uchar	*fb;
extern	int	tknoblink;		/* libtk/utils.c */

uchar*
attachscreen(Rectangle *r, ulong *chan, int *d, int *width, int *softscreen)
{
	if(fb == nil){
		memimageinit();
		fb = xalloc(Stride*H);
		if(fb == nil)
			return nil;
		memset(fb, 0xFF, Stride*H);
		/* windows are composed on the screen itself: see lhide.c */
		memlscreenflush = flushmemscreen;
		tknoblink = 1;		/* a blinking caret is an update of the panel each time */
	}
	*r = Rect(0, 0, W, H);
	*chan = GREY8;
	*d = 8;
	*width = Stride/4;
	*softscreen = 0;
	return fb;
}

uchar*
screenfb(int *w, int *h, int *stride)
{
	*w = W;
	*h = H;
	*stride = Stride;
	return fb;
}

void
flushmemscreen(Rectangle r)
{
	if(!rectclip(&r, Rect(0, 0, W, H)))
		return;
#if BOARD_PORTRAIT
	epddirty(r.min.y*BOARD_SCALE, Ph - r.max.x*BOARD_SCALE,
		r.max.y*BOARD_SCALE, Ph - r.min.x*BOARD_SCALE);
#else
	epddirty(r.min.x*BOARD_SCALE, r.min.y*BOARD_SCALE,
		r.max.x*BOARD_SCALE, r.max.y*BOARD_SCALE);
#endif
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
 * The screen on the console, run-length coded: scripts/fbdump2png.py
 * makes a picture of it.
 */
void
fbdump(void)
{
	char s[32];
	uchar *p, *e, *q;
	int y, n, col;

	if(fb == nil){
		print("fbdump: nothing has drawn yet\n");
		return;
	}
	uartquiet++;
	uartputs(s, snprint(s, sizeof s, "\nFBSTART %d %d\n", W, H));
	col = 0;
	for(y = 0; y < H; y++){
		p = fb + y*Stride;
		for(e = p + W; p < e; p = q){
			for(q = p+1; q < e && *q == *p; q++)
				;
			n = q - p;
			uartputs(s, snprint(s, sizeof s, "%dx%.2ux%c", n, *p,
				++col%8 == 0 ? '\n' : ' '));
		}
	}
	uartputs("\nFBEND\n", 7);
	uartquiet--;
}
