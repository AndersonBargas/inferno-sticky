#include	<lib9.h>

/* aligned words, 16 bytes a turn; a size over 2^31-1 sets nothing */
void*
memset(void *ap, int c, ulong n)
{
	uchar *p;
	int m = (int)n;
	u32int *w, v;

	p = ap;
	if(m >= 8){
		for(; (uintptr)p & 3; m--)
			*p++ = c;
		v = c & 0xFF;
		v |= v<<8;
		v |= v<<16;
		w = (u32int*)p;
		for(; m >= 16; m -= 16){
			w[0] = v;
			w[1] = v;
			w[2] = v;
			w[3] = v;
			w += 4;
		}
		for(; m >= 4; m -= 4)
			*w++ = v;
		p = (uchar*)w;
	}
	while(m > 0) {
		*p++ = c;
		m--;
	}
	return ap;
}
