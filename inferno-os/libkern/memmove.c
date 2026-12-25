#include	<lib9.h>

/* for testing only */
void*
memcpy(void *a1, void *a2, ulong n)
{
	return memmove(a1, a2, n);
}

/*
 * A word at a time where the size pays for it.  Every load and store is
 * aligned.  When source and destination are not aligned to each other,
 * each word stored is put together from two loaded ones, which assumes a
 * little-endian machine (the big-endian ones have a memmove in assembly).
 * A load may then take bytes next to the source, but only from a word that
 * has at least one byte of it, so never from another page or region.
 *
 * As always here: a size over 2^31-1 copies nothing, and the copy goes
 * down when the destination is above the source, up otherwise.
 */
void*
memmove(void *a1, void *a2, ulong n)
{
	int m = (int)n;
	int r, l;
	uchar *s, *d;
	u32int *ws, *wd, w, x, y, z;

	d = a1;
	s = a2;
	if(m <= 0)
		return a1;
	if(d > s){
		s += m;
		d += m;
		r = ((uintptr)s ^ (uintptr)d) & 3;
		if(m >= 4 && r == 0){
			for(; (uintptr)d & 3; m--)
				*--d = *--s;
			wd = (u32int*)d;
			ws = (u32int*)s;
			for(; m >= 16; m -= 16){
				ws -= 4;
				wd -= 4;
				w = ws[3];
				x = ws[2];
				y = ws[1];
				z = ws[0];
				wd[3] = w;
				wd[2] = x;
				wd[1] = y;
				wd[0] = z;
			}
			for(; m >= 4; m -= 4)
				*--wd = *--ws;
			d = (uchar*)wd;
			s = (uchar*)ws;
		}else if(m >= 16){
			for(; (uintptr)d & 3; m--)
				*--d = *--s;
			wd = (u32int*)d;
			r = ((uintptr)s & 3) * 8;
			l = 32 - r;
			ws = (u32int*)((uintptr)s & ~(uintptr)3);
			w = *ws;
			for(; m >= 8; m -= 8){
				ws -= 2;
				wd -= 2;
				x = ws[1];
				y = ws[0];
				wd[1] = w<<l | x>>r;
				wd[0] = x<<l | y>>r;
				w = y;
			}
			s -= d - (uchar*)wd;
			d = (uchar*)wd;
		}
		while(--m >= 0)
			*--d = *--s;
	}
	else{
		r = ((uintptr)s ^ (uintptr)d) & 3;
		if(m >= 4 && r == 0){
			for(; (uintptr)d & 3; m--)
				*d++ = *s++;
			wd = (u32int*)d;
			ws = (u32int*)s;
			for(; m >= 16; m -= 16){
				w = ws[0];
				x = ws[1];
				y = ws[2];
				z = ws[3];
				wd[0] = w;
				wd[1] = x;
				wd[2] = y;
				wd[3] = z;
				ws += 4;
				wd += 4;
			}
			for(; m >= 4; m -= 4)
				*wd++ = *ws++;
			d = (uchar*)wd;
			s = (uchar*)ws;
		}else if(m >= 16){
			for(; (uintptr)d & 3; m--)
				*d++ = *s++;
			wd = (u32int*)d;
			r = ((uintptr)s & 3) * 8;
			l = 32 - r;
			ws = (u32int*)((uintptr)s & ~(uintptr)3);
			w = *ws++;
			for(; m >= 8; m -= 8){
				x = ws[0];
				y = ws[1];
				wd[0] = w>>r | x<<l;
				wd[1] = x>>r | y<<l;
				w = y;
				ws += 2;
				wd += 2;
			}
			s += (uchar*)wd - d;
			d = (uchar*)wd;
		}
		while(--m >= 0)
			*d++ = *s++;
	}
	return a1;
}
