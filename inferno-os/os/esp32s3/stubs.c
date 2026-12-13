/*
 * Stubs para a primeira fatia do port: kernel single-threaded, sem
 * scheduler.  lock/unlock viram no-ops; quando o proc.c entrar, estes
 * simbolos vem de taslock.c.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"




/*
 * O libgcc do toolchain e compilado na ABI windowed, incompativel com o
 * nosso -mabi=call0.  Estas duas rotinas sao tudo que o formatador precisa
 * de 64 bits; implementadas em C elas saem na ABI certa.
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

/* shifts de 64 bits sem chamar o libgcc (que seria recursivo) */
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

ulong
getcallerpc(void *a)
{
	USED(a);
	return (ulong)__builtin_return_address(0);
}



/* usados pelo alloc.c quando ha Dis/processos de verdade */
void	*ptr;




/* talarm agora vem de os/port/alarm.c (checkalarms de verdade, §69) */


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
 * Soft-float/64-bit do libgcc: o libgcc do toolchain e' windowed ABI e nao
 * pode ser linkado com -mabi=call0.  O shell nao usa aritmetica real; estas
 * rotinas existem para o linker e retornam 0 se algum modulo usar real.
 */
double	__adddf3(double a, double b){ return a+b; }
double	__subdf3(double a, double b){ return a+b; }
double	__muldf3(double a, double b){ return a+b; }
double	__divdf3(double a, double b){ return a+b; }
double	__extendsfdf2(float a){ return a; }
float	__truncdfsf2(double a){ return a; }
int	__eqdf2(double a, double b){ return a==b? 0: 1; }
int	__nedf2(double a, double b){ return a==b? 0: 1; }
int	__ltdf2(double a, double b){ return a<b? -1: (a>b); }
int	__ledf2(double a, double b){ return a<=b? -1: 1; }
int	__gtdf2(double a, double b){ return a>b? 1: (a<b? -1: 0); }
int	__gedf2(double a, double b){ return a>=b? 1: -1; }
int	__fixdfsi(double a){ return (int)a; }
vlong	__fixdfdi(double a){ return (vlong)a; }
double	__floatsidf(int a){ return a; }
double	__floatdidf(vlong a){ return (double)(long)a; }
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

/* dispatch do JIT; nunca chamado (modulos nao sao compilados) */
void (*comvec)(void);

int
access(char *name, int mode)
{
	USED(name, mode);
	return -1;
}
