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

vlong
strtoll(char *s, char **end, int base)
{
	return strtol(s, end, base);
}

ulong
genrandom(void)
{
	return 0;
}


void
muxclose(Mnt *m)
{
	USED(m);
}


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
 * libgcc soft-float: the toolchain's libgcc is windowed ABI and cannot be
 * linked with -mabi=call0, so the linker needs these names from us.
 *
 * There is no double-precision soft-float in the kernel yet.  These used
 * to be written as `return a+b' (and the same for sub/mul/div), but the
 * ESP32-S3 has no double FPU: GCC compiles `a+b' on doubles into a call
 * to __adddf3, so each one called itself until the stack overflowed, and
 * sub/mul/div would have returned the sum anyway.  None of them can be
 * written in C without the routine it implements.
 *
 * Until a real soft-float is linked (libgcc's soft-fp or SoftFloat built
 * for call0, or the ROM routines through the windowed bridge), stop with
 * a message that names the routine.  A Limbo program that uses `real'
 * then fails loudly instead of corrupting the stack.
 */
static void
nosoftfloat(char *fn)
{
	panic("soft-float %s: double-precision floating point is not implemented in this kernel", fn);
}

#define	SFSTUB(ret, name, args)	ret name args { nosoftfloat(#name); return 0; }

SFSTUB(double,	__adddf3,	(double a, double b))
SFSTUB(double,	__subdf3,	(double a, double b))
SFSTUB(double,	__muldf3,	(double a, double b))
SFSTUB(double,	__divdf3,	(double a, double b))
SFSTUB(double,	__extendsfdf2,	(float a))
SFSTUB(float,	__truncdfsf2,	(double a))
SFSTUB(int,	__eqdf2,	(double a, double b))
SFSTUB(int,	__nedf2,	(double a, double b))
SFSTUB(int,	__ltdf2,	(double a, double b))
SFSTUB(int,	__ledf2,	(double a, double b))
SFSTUB(int,	__gtdf2,	(double a, double b))
SFSTUB(int,	__gedf2,	(double a, double b))
SFSTUB(int,	__fixdfsi,	(double a))
SFSTUB(vlong,	__fixdfdi,	(double a))
SFSTUB(double,	__floatsidf,	(int a))
SFSTUB(double,	__floatdidf,	(vlong a))
double	NaN(void){ return 0.0; }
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

void*
compile(void *m, int size, void *ml)
{
	USED(m); USED(size); USED(ml);
	return nil;
}

Chan*
mntauth(Chan *c, char *spec)
{
	USED(c); USED(spec);
	return nil;
}

long
mntversion(Chan *c, char *vers, int msize, int returnlen)
{
	USED(c); USED(vers); USED(msize); USED(returnlen);
	return 0;
}

void
freedyncode(void *m)
{
	USED(m);
}

Chan*
kdial(char *dest, char *local, char *dir)
{
	USED(dest); USED(local); USED(dir);
	return nil;
}

int
kannounce(char *addr, Chan *c)
{
	USED(addr); USED(c);
	return -1;
}

int
klisten(char *dir, Chan *c)
{
	USED(dir); USED(c);
	return -1;
}

int
export(int fd, char *dir, int flag)
{
	USED(fd); USED(dir); USED(flag);
	return -1;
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

/* JIT dispatch; never called (modules are not compiled) */
void (*comvec)(void);

int
access(char *name, int mode)
{
	USED(name, mode);
	return -1;
}
