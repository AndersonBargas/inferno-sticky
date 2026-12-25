#include	<lib9.h>

int
memcmp(void *a1, void *a2, ulong n)
{
	uchar *s1, *s2;
	uint c1, c2;
	u32int *w1, *w2;

	s1 = a1;
	s2 = a2;
	if(n >= 8 && (((uintptr)s1 ^ (uintptr)s2) & 3) == 0){
		for(; (uintptr)s1 & 3; n--){
			c1 = *s1++;
			c2 = *s2++;
			if(c1 != c2)
				return c1 > c2 ? 1 : -1;
		}
		/* skip the equal words; the bytes below find which is greater */
		w1 = (u32int*)s1;
		w2 = (u32int*)s2;
		for(; n >= 16; n -= 16){
			if(w1[0] != w2[0] || w1[1] != w2[1]
			|| w1[2] != w2[2] || w1[3] != w2[3])
				break;
			w1 += 4;
			w2 += 4;
		}
		for(; n >= 4 && *w1 == *w2; n -= 4){
			w1++;
			w2++;
		}
		s1 = (uchar*)w1;
		s2 = (uchar*)w2;
	}
	while(n > 0) {
		c1 = *s1++;
		c2 = *s2++;
		if(c1 != c2) {
			if(c1 > c2)
				return 1;
			return -1;
		}
		n--;
	}
	return 0;
}
