/*
 * What the portable kernel expects from an architecture and RV32 does not
 * have (yet): FPU context, loadable native modules.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

void	*ptr;

/* the libraries link against a function; the kernel uses fns.h's macro */
#undef	getcallerpc
ulong
getcallerpc(void *a)
{
	USED(a);
	return (ulong)__builtin_return_address(0);
}

/* 64 bits for real: strtol saturates, and /dev/time is in microseconds */
vlong
strtoll(char *s, char **end, int base)
{
	char *p;
	uvlong n;
	int c, v, neg, ndig;

	p = s;
	while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\f' || *p == '\r' || *p == '\v')
		p++;
	neg = 0;
	if(*p == '-' || *p == '+')
		if(*p++ == '-')
			neg = 1;
	if(base == 0){
		if(*p != '0')
			base = 10;
		else if(p[1] == 'x' || p[1] == 'X'){
			p += 2;
			base = 16;
		}else
			base = 8;
	}else if(base == 16 && *p == '0' && (p[1] == 'x' || p[1] == 'X'))
		p += 2;
	n = 0;
	ndig = 0;
	if(base >= 2 && base <= 36)
		for(;; p++, ndig++){
			c = *p;
			if(c >= '0' && c <= '9')
				v = c - '0';
			else if(c >= 'a' && c <= 'z')
				v = c - 'a' + 10;
			else if(c >= 'A' && c <= 'Z')
				v = c - 'A' + 10;
			else
				break;
			if(v >= base)
				break;
			n = n*base + v;
		}
	if(ndig == 0)
		p = s;
	if(end != nil)
		*end = p;
	return neg ? -(vlong)n : (vlong)n;
}

/* the FPU is off: no context to keep */
void
FPsave(void *p)
{
	USED(p);
}

void
FPrestore(void *p)
{
	USED(p);
}

void
fpinit(void)
{
}

/* native modules loaded at run time: none */
void
freedyncode(void *m)
{
	USED(m);
}

int
dynloadable(void *m)
{
	USED(m);
	return 0;
}

void
freedyndata(void *m)
{
	USED(m);
}

void*
newdyndata(void *m)
{
	USED(m);
	return nil;
}

void*
newdyncode(void *m)
{
	USED(m);
	return nil;
}

int
access(char *name, int mode)
{
	USED(name, mode);
	return -1;
}
