/*
 * Stubs for the first slice of the port: single-threaded kernel, no
 * scheduler.  lock/unlock become no-ops; when proc.c comes in, these
 * symbols come from taslock.c.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"




/*
 * The toolchain's libgcc is compiled with the windowed ABI, incompatible
 * with our -mabi=call0.  These two routines are all the formatter needs
 * from 64-bit; implemented in C they come out in the right ABI.
 */
uvlong
__udivdi3(uvlong a, uvlong b)
{
	uvlong q, r;
	int i;

	if(b == 0)
		return 0;
	q = 0;
	r = 0;
	for(i = 63; i >= 0; i--){
		r = (r << 1) | ((a >> i) & 1);
		if(r >= b){
			r -= b;
			q |= 1ULL << i;
		}
	}
	return q;
}

uvlong
__umoddi3(uvlong a, uvlong b)
{
	uvlong r;
	int i;

	if(b == 0)
		return 0;
	r = 0;
	for(i = 63; i >= 0; i--){
		r = (r << 1) | ((a >> i) & 1);
		if(r >= b)
			r -= b;
	}
	return r;
}

/* 64-bit shifts without calling libgcc (which would be recursive) */
typedef union { uvlong ll; ulong w[2]; } U64;	/* w[0] = low (little endian) */

uvlong
__lshrdi3(uvlong a, int n)
{
	U64 u;

	u.ll = a;
	if(n <= 0)
		return a;
	if(n >= 64)
		return 0;
	if(n >= 32){
		u.w[0] = u.w[1] >> (n-32);
		u.w[1] = 0;
	}else{
		u.w[0] = (u.w[0] >> n) | (u.w[1] << (32-n));
		u.w[1] >>= n;
	}
	return u.ll;
}

uvlong
__ashldi3(uvlong a, int n)
{
	U64 u;

	u.ll = a;
	if(n <= 0)
		return a;
	if(n >= 64)
		return 0;
	if(n >= 32){
		u.w[1] = u.w[0] << (n-32);
		u.w[0] = 0;
	}else{
		u.w[1] = (u.w[1] << n) | (u.w[0] >> (32-n));
		u.w[0] <<= n;
	}
	return u.ll;
}

void
setpanic(void)
{
	uartquiet = 0;		/* a panic always reaches the UART */
}

/*
 * Kernel code gets getcallerpc() as a macro from fns.h.  The libraries
 * (libinterp's D2B poolfault, through include/kern.h) still link against a
 * function; with call0 there is no frame chain to walk, so this one can
 * only report its own caller, which is the function that asked.
 */
#undef	getcallerpc
ulong
getcallerpc(void *a)
{
	USED(a);
	return (ulong)__builtin_return_address(0);
}




/* used by alloc.c when there are real Dis/processes */
void	*ptr;




/* talarm now comes from os/port/alarm.c (real checkalarms, §69) */


vlong
__divdi3(vlong a, vlong b)
{
	int neg;
	uvlong ua, ub;

	neg = 0;
	if(a < 0){ a = -a; neg ^= 1; }
	if(b < 0){ b = -b; neg ^= 1; }
	ua = a;
	ub = b;
	ua = __udivdi3(ua, ub);
	return neg ? -(vlong)ua : (vlong)ua;
}

/*
 * strtoll de verdade, em 64 bits.  O stub antigo chamava strtol, que
 * satura em 2^31-1: `big string' do Limbo (cvtcl) le /dev/time em
 * microssegundos (~1.8e15), virava 2147483647, e o daytime->now() do
 * date dava sempre 2147 s (Thu Jan 01 00:35:47 1970).  A escrita em
 * /dev/time (devcons) tambem passa por aqui.
 */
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

#ifndef KEYRING
/* without libsec (KEYRING=0) nothing fills this; with it, libsec's
 * genrandom (X9.17 seeded from /dev/random) must win: a stub here made
 * every key and nonce zero and genprime loop forever */
void
genrandom(uchar *p, int n)
{
	USED(p); USED(n);
}
#endif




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


/*
 * Double-precision soft-float (__adddf3, __muldf3, __ltdf2, ...) comes
 * from libsoftfp.a: libgcc's Xtensa routines assembled for call0
 * (softfp/, docs/float.md).  NaN/Inf/isNaN/isInf from libkern/nan-arm.c.
 */
unsigned
__bswapsi2(unsigned a)
{
	union { unsigned u; unsigned char b[4]; } in, out;
	volatile unsigned char *ip, *op;
	int i;

	in.u = a;
	ip = in.b;
	op = out.b;
	for(i = 0; i < 4; i++)
		op[i] = ip[3-i];
	return out.u;
}

unsigned long long
__bswapdi2(unsigned long long a)
{
	return ((unsigned long long)__bswapsi2((unsigned)a) << 32) |
		__bswapsi2((unsigned)(a >> 32));
}

vlong
__ashrdi3(vlong a, int n)
{
	U64 u;

	u.ll = a;
	if(n <= 0)
		return a;
	if(n >= 64)
		return u.w[1] & 0x80000000UL ? -1 : 0;
	if(n >= 32){
		u.w[0] = (long)u.w[1] >> (n-32);
		u.w[1] = (long)u.w[1] >> 31;
	}else{
		u.w[0] = (u.w[0] >> n) | (u.w[1] << (32-n));
		u.w[1] = (long)u.w[1] >> n;
	}
	return u.ll;
}

vlong
__moddi3(vlong a, vlong b)
{
	int neg = 0;
	vlong r;

	if(a < 0){ a = -a; neg = 1; }
	if(b < 0)
		b = -b;
	r = (vlong)__umoddi3((uvlong)a, (uvlong)b);
	return neg ? -r : r;
}

void
fpinit(void)
{
}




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
