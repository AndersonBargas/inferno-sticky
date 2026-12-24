/*
 * MEMTEST=1: memmove, memset and memcmp (libkern) against the byte loops
 * they replaced, with the code and in the memories of this machine
 * (scripts/test-mem.sh is the longer test, on the host).  Prints
 * "memtest: all ok" or the case that failed, and before it the CPU cycles
 * of both, the least of a few runs with the interrupts off:
 *
 *	memtest: psram move 1024 off 0/1: bytes N now M
 *
 * off is the offset of the destination and of the source in a word.
 * In QEMU CCOUNT follows the host's clock: the times only mean something
 * on the chip.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	Big	= 96*1024,	/* a frame buffer; two do not fit in the D-cache */
	Dram	= 4*1024,	/* the largest size in DRAM, which is short */
	Slack	= 64,
	Area	= 192,		/* compared whole by the check */
	Runs	= 5,
};

static ulong
ccount(void)
{
	ulong c;

	__asm__ __volatile__("rsr.ccount %0" : "=a"(c));
	return c;
}

/* the code before, as it was */
static void*
bytemove(void *a1, void *a2, ulong n)
{
	int m = (int)n;
	uchar *s, *d;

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
byteset(void *ap, int c, ulong n)
{
	char *p;
	int m = (int)n;

	p = ap;
	while(m > 0){
		*p++ = c;
		m--;
	}
	return ap;
}

static int
bytecmp(void *a1, void *a2, ulong n)
{
	uchar *s1, *s2;
	uint c1, c2;

	s1 = a1;
	s2 = a2;
	while(n > 0){
		c1 = *s1++;
		c2 = *s2++;
		if(c1 != c2)
			return c1 > c2 ? 1 : -1;
		n--;
	}
	return 0;
}

static int
bad(char *mem, char *what, int d, int s, int n)
{
	print("memtest: FAILED: %s %s: %d %d size %d\n", mem, what, d, s, n);
	return 1;
}

/* x and y get the same operations, one from each version */
static int
check(char *mem, uchar *x, uchar *y)
{
	int d, s, n, i;

	for(n = 0; n <= 40; n++){
		for(i = 0; i < Area; i++)
			x[i] = y[i] = i*7 + n;
		for(d = 64; d < 88; d++)
			for(s = 64; s < 88; s++){
				if(d >= 68 && s >= 68)
					continue;
				if(memmove(x+d, x+s, n) != x+d)
					return bad(mem, "move result", d, s, n);
				bytemove(y+d, y+s, n);
				if(bytecmp(x, y, Area) != 0)
					return bad(mem, "move", d, s, n);
				x[s] = y[s] = d + s;
			}
		for(d = 8; d < 12; d++){
			memset(x+d, 0x180+n, n);
			byteset(y+d, 0x180+n, n);
			if(bytecmp(x, y, Area) != 0)
				return bad(mem, "set", d, 0, n);
		}
		for(d = 0; d < 4; d++)
			for(s = 0; s < 4; s++){
				for(i = 0; i < 48; i++)
					x[d+i] = y[s+i] = i;
				if(memcmp(x+d, y+s, n) != 0)
					return bad(mem, "cmp equal", d, s, n);
				for(i = 0; i < n; i++){
					x[d+i] ^= 0x80;
					if(memcmp(x+d, y+s, n) != 1 || memcmp(y+s, x+d, n) != -1)
						return bad(mem, "cmp", d, s, n);
					x[d+i] ^= 0x80;
				}
			}
		tsleep(&up->sleep, return0, nil, 0);	/* let the others run */
	}
	return 0;
}

static ulong
time1(int op, int old, uchar *d, uchar *s, int n)
{
	ulong t, best;
	int i, x;

	best = ~0;
	for(i = 0; i < Runs; i++){
		x = splhi();
		t = ccount();
		switch(op){
		case 'm':
			(old ? bytemove : memmove)(d, s, n);
			break;
		case 's':
			(old ? byteset : memset)(d, 0, n);
			break;
		case 'c':
			(old ? bytecmp : memcmp)(d, s, n);
			break;
		}
		t = ccount() - t;
		splx(x);
		if(t < best)
			best = t;
	}
	return best;
}

static void
timeall(char *mem, uchar *a, uchar *b, int big)
{
	int size[] = { 4, 16, 64, 1024, 0 };
	static struct {
		char	*name;
		int	op, d, s;
	} op[] = {
		{ "move", 'm', 0, 0 },
		{ "move", 'm', 0, 1 },
		{ "set", 's', 0, 0 },
		{ "cmp", 'c', 0, 0 },
		{ "cmp", 'c', 0, 1 },
	};
	int i, j;
	ulong t0, t1;

	size[nelem(size)-1] = big;
	/* all zero, so that cmp goes to the end */
	memset(a, 0, big + Slack);
	memset(b, 0, big + Slack);
	for(i = 0; i < nelem(op); i++)
		for(j = 0; j < nelem(size); j++){
			t0 = time1(op[i].op, 1, a+op[i].d, b+op[i].s, size[j]);
			t1 = time1(op[i].op, 0, a+op[i].d, b+op[i].s, size[j]);
			print("memtest: %s %s %d off %d/%d: bytes %lud now %lud\n",
				mem, op[i].name, size[j], op[i].d, op[i].s, t0, t1);
			tsleep(&up->sleep, return0, nil, 0);
		}
	/* down, one word apart: what an insertion in an array does */
	t0 = time1('m', 1, a+4, a, big);
	t1 = time1('m', 0, a+4, a, big);
	print("memtest: %s move %d down: bytes %lud now %lud\n", mem, big, t0, t1);
}

void
memtest(void*)
{
	/* .bss is internal DRAM, malloc is PSRAM */
	static uchar da[Dram+Slack], db[Dram+Slack];
	uchar *pa, *pb;
	int nfail;

	tsleep(&up->sleep, return0, nil, 1000);
	pa = malloc(Big+Slack);
	pb = malloc(Big+Slack);
	nfail = check("dram", da, db);
	if(pa == nil || pb == nil)
		nfail += bad("psram", "no memory", 0, 0, Big);
	else{
		nfail += check("psram", pa, pb);
		timeall("psram", pa, pb, Big);
	}
	timeall("dram", da, db, Dram);
	free(pa);
	free(pb);
	if(nfail == 0)
		print("memtest: all ok\n");
	pexit("", 0);
}
