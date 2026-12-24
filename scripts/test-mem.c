/*
 * Differential test of libkern's memmove, memset and memcmp against the
 * byte loops they replaced (scripts/test-mem.sh).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

typedef unsigned char uchar;
typedef unsigned long ulong;

void	*k_memmove(void*, void*, ulong);
void	*k_memcpy(void*, void*, ulong);
void	*k_memset(void*, int, ulong);
int	k_memcmp(void*, void*, ulong);

/* the code before the change */
static void*
o_memmove(void *a1, void *a2, ulong n)
{
	int m = (int)n;
	volatile uchar *s, *d;

	d = a1;
	s = a2;
	if(d > s){
		s += m;
		d += m;
		while(--m >= 0)
			*--d = *--s;
	}else
		while(--m >= 0)
			*d++ = *s++;
	return a1;
}

static void*
o_memset(void *ap, int c, ulong n)
{
	volatile char *p = ap;
	int m = (int)n;

	while(m > 0){
		*p++ = c;
		m--;
	}
	return ap;
}

static int
o_memcmp(void *a1, void *a2, ulong n)
{
	uchar *s1 = a1, *s2 = a2;

	for(; n > 0; n--, s1++, s2++)
		if(*s1 != *s2)
			return *s1 > *s2 ? 1 : -1;
	return 0;
}

enum { Buf = 512 };

static ulong ntest;

static void
fail(char *what, long a, long b, long n)
{
	printf("test-mem: FAIL %s: a=%ld b=%ld n=%ld\n", what, a, b, n);
	exit(1);
}

static void
fill(uchar *p, int n)
{
	static unsigned x = 2463534242u;

	while(n-- > 0){
		x ^= x<<13;
		x ^= x>>17;
		x ^= x<<5;
		*p++ = x;
	}
}

/* the whole buffer is compared, so a byte written outside is seen */
static void
move1(uchar *x, uchar *y, int d, int s, ulong n)
{
	if(k_memmove(x+d, x+s, n) != x+d)
		fail("memmove result", d, s, n);
	o_memmove(y+d, y+s, n);
	if(o_memcmp(x, y, Buf) != 0)
		fail("memmove", d, s, n);
	ntest++;
}

/* 2 pages with an unmapped one on each side */
static uchar*
guarded(long pg)
{
	uchar *p;

	p = mmap(NULL, 4*pg, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
	if(p == MAP_FAILED || mprotect(p+pg, 2*pg, PROT_READ|PROT_WRITE) < 0){
		perror("mmap");
		exit(1);
	}
	return p+pg;
}

int
main(void)
{
	static uchar xb[Buf+8] __attribute__((aligned(16))), yb[Buf+8] __attribute__((aligned(16)));
	uchar *x = xb, *y = yb, *p, *q;
	int d, s, n, i, c, r;
	long pg;

	/* memmove: every alignment pair and overlap distance up to 40 */
	fill(x, Buf);
	o_memmove(y, x, Buf);
	for(n = 0; n <= 100; n++)
		for(d = 64; d < 108; d++)
			for(s = 64; s < 108; s++){
				if(d >= 68 && s >= 68)
					continue;	/* the same distances again */
				move1(x, y, d, s, n);
				if((ntest & 0x3f) == 0){
					fill(x, Buf);
					o_memmove(y, x, Buf);
				}
			}
	/* apart, up and down */
	for(n = 0; n <= 200; n++)
		for(d = 0; d < 4; d++)
			for(s = 0; s < 4; s++){
				fill(x, Buf);
				o_memmove(y, x, Buf);
				move1(x, y, 8+d, 256+s, n);
				move1(x, y, 256+d, 8+s, n);
			}
	/* sizes that are negative as an int do nothing */
	k_memmove(x+8, x+100, 0x80000000UL);
	k_memmove(x+8, x+100, 0xFFFFFFFFUL);
	k_memmove(x+100, x+8, 0x80000000UL);
	k_memmove(x+100, x+8, 0xFFFFFFFFUL);
	k_memset(x+8, 1, 0x80000000UL);
	k_memset(x+8, 1, 0xFFFFFFF0UL);
	k_memcpy(x+9, x+100, 31);
	o_memmove(y+9, y+100, 31);
	if(o_memcmp(x, y, Buf) != 0)
		fail("size over 2^31 or memcpy", 0, 0, 0);

	/* memset: the value is taken as a byte */
	for(n = 0; n <= 100; n++)
		for(d = 8; d < 16; d++){
			static int val[] = { 0, 1, 0x80, 0xFF, -1, 0x1234, -256 };

			for(i = 0; i < sizeof val/sizeof val[0]; i++){
				fill(x, Buf);
				o_memmove(y, x, Buf);
				if(k_memset(x+d, val[i], n) != x+d)
					fail("memset result", d, val[i], n);
				o_memset(y+d, val[i], n);
				if(o_memcmp(x, y, Buf) != 0)
					fail("memset", d, val[i], n);
				ntest++;
			}
		}

	/* memcmp: equal, and different at each byte, with noise after it */
	for(n = 0; n <= 80; n++)
		for(d = 0; d < 4; d++)
			for(s = 0; s < 4; s++)
				for(i = -1; i < n+2; i++){
					fill(x, 128);
					fill(y, 128);
					o_memmove(y+s, x+d, i < 0 ? n : i);
					for(c = 0; c < 2; c++){
						if(i >= 0){
							x[d+i] = c ? 0x7F : 0x80;
							y[s+i] = c ? 0x80 : 0x7F;
						}
						r = k_memcmp(x+d, y+s, n);
						if(r != o_memcmp(x+d, y+s, n))
							fail("memcmp", d, s, n);
						ntest++;
					}
				}

	/* at the edge of what is mapped: a word may not reach outside */
	pg = sysconf(_SC_PAGESIZE);
	p = guarded(pg);
	q = guarded(pg);
	for(n = 0; n <= 64; n++)
		for(d = 0; d < 4; d++){
			fill(p, 2*pg);
			/* the source, then the destination, ends/starts at the edge */
			k_memmove(q+pg+d, p+2*pg-n, n);
			if(o_memcmp(q+pg+d, p+2*pg-n, n) != 0) fail("edge", 0, d, n);
			k_memmove(q+pg+d, p, n);
			if(o_memcmp(q+pg+d, p, n) != 0) fail("edge", 1, d, n);
			k_memmove(p+2*pg-n, q+pg+d, n);
			k_memmove(p, q+pg+d, n);
			k_memmove(p+pg+d, p+2*pg-n, n);		/* same buffer: up ... */
			k_memmove(p+pg+d, p, n);		/* ... and down */
			k_memset(p+2*pg-n, d, n);
			k_memset(p, d, n);
			k_memset(q, d, n);
			k_memset(q+2*pg-n, d, n);
			if(k_memcmp(p, q, n) != 0 || k_memcmp(p+2*pg-n, q+2*pg-n, n) != 0)
				fail("edge memcmp", 0, d, n);
			k_memcmp(p+2*pg-n, q+pg+d, n);
			ntest += 11;
		}
	printf("test-mem: %lu cases ok\n", ntest);
	return 0;
}
