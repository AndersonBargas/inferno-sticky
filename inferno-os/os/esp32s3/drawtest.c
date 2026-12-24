/*
 * DRAWTEST=1: the CPU cycles memimagedraw (libmemdraw) takes for what the
 * screens of the Sticky are made of, the least of a few runs with the
 * interrupts off.  The images are in PSRAM, as the window system's are:
 *
 *	drawtest: letter k1 on k8 7x11: N cycles
 *
 * The pixels are checked by scripts/test-draw.sh, on the host.
 * In QEMU CCOUNT follows the host's clock (or, with ICOUNT, counts
 * instructions): only the chip tells how long a drawing takes.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include <draw.h>
#include <memdraw.h>

enum {
	Wid	= 400,
	Ht	= 240,
	Runs	= 5,
	Slow	= 1,
};

static struct {
	char	*name;
	/*
	 * mask 0: opaque.  Slow: opaque too, but of two pixels, which
	 * memoptdraw does not look for: the drawing goes to alphadraw
	 */
	ulong	dst, src, mask;
	int	repl;		/* the source is one pixel */
	int	w, h;
	int	dx, sx, mx;	/* where in each */
	int	op;
} tests[] = {
	{ "fill k8",		GREY8, GREY1, 0, 1,	400, 240, 0, 0, 0, SoverD },
	{ "fill k8",		GREY8, GREY1, 0, 1,	57, 14, 3, 0, 0, SoverD },
	{ "copy k8",		GREY8, GREY8, 0, 0,	400, 240, 0, 0, 0, SoverD },
	{ "copy k8",		GREY8, GREY8, 0, 0,	199, 100, 3, 0, 0, SoverD },
	{ "letter k1 on k8",	GREY8, GREY1, GREY1, 1,	7, 11, 101, 0, 53, SoverD },
	{ "letter k1 on k8",	GREY8, GREY1, GREY1, 1,	14, 20, 101, 0, 53, SoverD },
	{ "letter to the cache", GREY1, GREY1, 0, 0,	7, 11, 101, 54, 0, S },
	{ "same, pixel by pixel", GREY1, GREY1, Slow, 0, 7, 11, 101, 54, 0, S },
	{ "letter to the cache", GREY1, GREY1, 0, 0,	14, 20, 101, 54, 0, S },
	{ "same, pixel by pixel", GREY1, GREY1, Slow, 0, 14, 20, 101, 54, 0, S },
	{ "icon m8 on k8",	GREY8, CMAP8, 0, 0,	32, 32, 101, 0, 0, SoverD },
	{ "image r8g8b8 on k8",	GREY8, RGB24, 0, 0,	200, 100, 0, 0, 0, SoverD },
	{ "k8 on k8 by a k1 mask", GREY8, GREY8, GREY1, 0, 400, 240, 0, 0, 0, SoverD },
	{ "k8 on k8 by a k8 mask", GREY8, GREY8, GREY8, 0, 200, 100, 0, 0, 0, SoverD },
};

static ulong
ccount(void)
{
	ulong c;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(c));
	return c;
}

/* wid 0: a whole screen; otherwise replicated, all zeros or all ones */
static Memimage*
mk(ulong chan, int wid, int val)
{
	Memimage *i;
	uchar *p, *e;

	i = allocmemimage(wid ? Rect(0, 0, wid, 1) : Rect(0, 0, Wid, Ht), chan);
	if(i == nil)
		return nil;
	p = i->data->bdata;
	e = p + i->width*sizeof(ulong)*Dy(i->r);
	while(p < e)
		*p++ = wid ? val : nrand(256) & (nrand(256) | nrand(256));
	if(wid){
		i->flags |= Frepl;
		i->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
	}
	return i;
}

void
drawtest(void*)
{
	Memimage *d, *s, *m;
	Rectangle r;
	ulong t, best;
	int i, n, x;

	tsleep(&up->sleep, return0, nil, 1000);
	memimageinit();
	for(i = 0; i < nelem(tests); i++){
		d = mk(tests[i].dst, 0, 0);
		s = mk(tests[i].src, tests[i].repl, 0);
		m = nil;
		if(tests[i].mask == Slow)
			m = mk(GREY1, 2, 0xFF);
		else if(tests[i].mask != 0)
			m = mk(tests[i].mask, 0, 0);
		if(d == nil || s == nil || m == nil && tests[i].mask != 0)
			print("drawtest: no memory\n");
		else{
			r = Rect(0, 0, tests[i].w, tests[i].h);
			best = ~0;
			for(n = 0; n < Runs; n++){
				x = splhi();
				t = ccount();
				memimagedraw(d, rectaddpt(r, Pt(tests[i].dx, 0)),
					s, Pt(tests[i].sx, 0), m, Pt(tests[i].mx, 0), tests[i].op);
				t = ccount() - t;
				splx(x);
				if(t < best)
					best = t;
			}
			print("drawtest: %s %dx%d: %lud cycles\n", tests[i].name, tests[i].w, tests[i].h, best);
		}
		freememimage(d);
		freememimage(s);
		freememimage(m);
		tsleep(&up->sleep, return0, nil, 0);	/* let the others run */
	}
	print("drawtest: done\n");
	pexit("", 0);
}
