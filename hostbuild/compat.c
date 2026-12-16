/* Funcoes que o limbo usa e que nao existem neste tree de lib9. */
#include <lib9.h>

void*
mallocz(unsigned long n, int clr)
{
	void *p = malloc(n);
	if(p && clr)
		memset(p, 0, n);
	return p;
}

Rune*
runebsearch(Rune c, Rune *t, int n, int ne)
{
	Rune *p;
	int m;

	while(n > 1){
		m = n/2;
		p = t + m*ne;
		if(c >= p[0]){
			t = p;
			n = n-m;
		}else
			n = m;
	}
	if(n && c == t[0])
		return t;
	return 0;
}

Rune*
runevsmprint(char *fmt, va_list ap)
{
	char *s;
	Rune *r;
	int n;

	s = vsmprint(fmt, ap);
	if(s == 0)
		return 0;
	n = utflen(s)+1;
	r = malloc(n*sizeof(Rune));
	if(r)
		chartorune(r, s);
	free(s);
	return r;
}

int
runevsnprint(Rune *buf, int len, char *fmt, va_list ap)
{
	char tmp[1024], *p;
	int n;

	n = vsnprint(tmp, sizeof(tmp), fmt, ap);
	if(len <= 0)
		return n;
	p = tmp;
	while(len > 1 && *p){
		p += chartorune(buf, p);
		buf++;
		len--;
	}
	*buf = 0;
	return n;
}

/*
 * MD5 (RFC 1321), one shot: the only caller is limbo/types.c, which hashes
 * a module's type string into the 32-bit signature that the Dis loader
 * checks at link time (the first 4 bytes of the digest).  This used to be
 * a stub that returned 0, so every function got signature 0 (or 0x66):
 * the .dis files and the kernel's sysmod.h agreed with each other, but
 * not with any other Inferno, and the link-time type check was void.
 * Plain 32-bit arithmetic, so it is right on LP64 hosts as well.
 */
typedef unsigned int md5w;

static md5w
md5rol(md5w x, int c)
{
	return (x << c) | (x >> (32 - c));
}

static void
md5block(md5w h[4], const uchar *p)
{
	static const md5w K[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
		0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
		0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
		0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
		0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
		0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
	};
	static const int R[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
	};
	md5w w[16], a, b, c, d, f, t;
	int i, g;

	for(i = 0; i < 16; i++)
		w[i] = p[4*i] | (md5w)p[4*i+1]<<8 | (md5w)p[4*i+2]<<16 | (md5w)p[4*i+3]<<24;
	a = h[0]; b = h[1]; c = h[2]; d = h[3];
	for(i = 0; i < 64; i++){
		if(i < 16){
			f = (b & c) | (~b & d);
			g = i;
		}else if(i < 32){
			f = (d & b) | (~d & c);
			g = (5*i + 1) % 16;
		}else if(i < 48){
			f = b ^ c ^ d;
			g = (3*i + 5) % 16;
		}else{
			f = c ^ (b | ~d);
			g = (7*i) % 16;
		}
		t = d;
		d = c;
		c = b;
		b = b + md5rol(a + f + K[i] + w[g], R[i]);
		a = t;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

void*
md5(uchar *d, ulong n, uchar *digest, void *state)
{
	md5w h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
	uchar buf[128];
	unsigned long long bits;
	ulong i, r;

	USED(state);
	for(i = 0; i + 64 <= n; i += 64)
		md5block(h, d + i);
	r = n - i;
	memset(buf, 0, sizeof buf);
	memmove(buf, d + i, r);
	buf[r] = 0x80;
	r = r < 56 ? 64 : 128;
	bits = (unsigned long long)n * 8;
	for(i = 0; i < 8; i++)
		buf[r - 8 + i] = bits >> (8*i);
	md5block(h, buf);
	if(r == 128)
		md5block(h, buf + 64);
	for(i = 0; i < 16; i++)
		digest[i] = h[i/4] >> (8*(i%4));
	return nil;
}

double
NaN(void)
{
	return __builtin_nan("");
}

int
__readflm(void *f)
{
	return 0;
}

int
__setflm(void *f)
{
	return 0;
}

Rune*
_runebsearch(Rune c, Rune *t, int n, int ne)
{
	return runebsearch(c, t, n, ne);
}

void
FPcontrol(void *h)
{
	USED(h);
}

void
FPinit(void)
{
}

unsigned long
getcallerpc(void *a)
{
	USED(a);
	return (unsigned long)__builtin_return_address(0);
}
