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

void
md5(uchar *d, ulong n, uchar *digest, uchar *key)
{
	USED(d); USED(n); USED(key);
	memset(digest, 0, 16);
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
