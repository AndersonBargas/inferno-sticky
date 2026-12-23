/*
 * The panel's images, apart from the hardware.
 *
 * A pixel of e-paper moves while it is driven: the bus carries, for every
 * pixel and scan, 01 towards black, 10 towards white, 00 leave it.  Only
 * black and white are used, greys are dithered: true greys take a
 * waveform calibrated on the glass.
 */
#include "u.h"
#include "../port/lib.h"
#include "board.h"
#include "epd.h"

/* ordered dither: a grey is white where it is above the threshold */
static uchar bayer[4][4] = {
	{  8, 136,  40, 168},
	{200,  72, 232, 104},
	{ 56, 184,  24, 152},
	{248, 120, 216,  88},
};

/*
 * Bit plane of a GREY8 screen, only for the rectangle r of the panel
 * (x0 y0 x1 y1), widened to whole bytes.  The screen is w by h pixels,
 * stride bytes a row.
 */
void
epdwant(uchar *plane, uchar *fb, int w, int h, int stride, int *r)
{
	uchar *d, *p, *b;
	int x, y, i, v, step, scale;

#if BOARD_PORTRAIT
	/* the top of the screen is the start of the rows; its left, the last row */
	scale = Pw/h;
	step = stride;
#else
	scale = Pw/w;
	step = 1;
#endif
	for(y = r[1]; y < r[3]; y++){
#if BOARD_PORTRAIT
		p = fb + (Ph-1-y)/scale;
#else
		p = fb + y/scale*stride;
#endif
		b = bayer[y&3];
		d = plane + y*Prow + r[0]/8;
		for(x = r[0] & ~7; x < r[2]; x += 8){
			v = 0;
			for(i = 0; i < 8; i++)
				v = v<<1 | p[(x+i)/scale*step] >= b[i&3];
			*d++ = v;
		}
	}
}

/*
 * Lines for the bus that take the glass from now to want, one after the
 * other in out; the number of pixels that move.
 */
int
epddrive(uchar *out, uchar *now, uchar *want)
{
	static uchar two[16];		/* 4 bits to 01 for each one set */
	int x, y, c, w, n;

	if(two[1] == 0)
		for(x = 0; x < 16; x++)
			two[x] = (x&8)<<3 | (x&4)<<2 | (x&2)<<1 | x&1;
	n = 0;
	for(y = 0; y < Lines; y++){
		for(x = 0; x < Lead; x++)
			*out++ = 0;
		if(y >= Ph){
			memset(out, 0, Lbytes-Lead);
			out += Lbytes-Lead;
			continue;
		}
		for(x = 0; x < Prow; x++){
			w = *want++;
			c = *now++ ^ w;
			if(c == 0){
				*out++ = 0;
				*out++ = 0;
				continue;
			}
			w &= c;
			c &= ~w;		/* w: to white, c: to black */
			*out++ = two[w>>4]<<1 | two[c>>4];
			*out++ = two[w&15]<<1 | two[c&15];
			for(w |= c; w != 0; w &= w-1)
				n++;
		}
	}
	return n;
}
