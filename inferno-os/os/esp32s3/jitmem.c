/*
 * Executable PSRAM for generated code (the Dis JIT).
 *
 * The cache MMU of the S3 is shared by the data bus and the instruction
 * bus: the entry index is (vaddr & 0x1FFFFFF) >> 16, so the 64 KB PSRAM
 * page that psram.c maps at 0x3C800000+n (data bus) is also visible at
 * 0x42800000+n (instruction bus).  Code is written through the D-cache
 * at the data address and executed at the instruction address, after
 * the two caches are synchronised:
 *
 *   1. write back the D-cache lines of the range, so PSRAM holds the
 *      new bytes (the I-cache reads PSRAM, not the D-cache);
 *   2. invalidate the I-cache lines of the instruction-bus range, so
 *      no stale line of an earlier use of the same memory survives.
 *
 * Both are the EXTMEM "sync" operations (address + size, start bit,
 * wait for done), the same registers ESP-IDF's Cache_WriteBack_Addr and
 * Cache_Invalidate_Addr program.  This is what IDF's
 * CONFIG_SPIRAM_FETCH_INSTRUCTIONS relies on to run .text from PSRAM.
 *
 * Internal SRAM would be faster but is ~60 KB in all and already
 * shared with the pool; PSRAM code goes through the 32 KB I-cache like
 * the flash code does, so a hot loop runs from cache either way.
 */
#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"interp.h"
#include	"raise.h"

enum {
	EXTMEM		= 0x600C4000,
	DSYNCCTRL	= 0x28,
	DSYNCADDR	= 0x2C,
	DSYNCSIZE	= 0x30,
	ISYNCCTRL	= 0x88,
	ISYNCADDR	= 0x8C,
	ISYNCSIZE	= 0x90,

	DINVAL		= 1<<0,
	DWRITEBACK	= 1<<1,
	DDONE		= 1<<3,
	IINVAL		= 1<<0,
	IDONE		= 1<<1,

	DBUSPSRAM	= 0x3C000000,
	IBUSPSRAM	= 0x42000000,
	IBUSOFF		= IBUSPSRAM - DBUSPSRAM,

	LINE		= 64,		/* larger of the two cache lines */
	SYNCSPIN	= 1000000,
};

#define	EXT(r)	(*(volatile ulong*)(EXTMEM+(r)))

static int
syncwait(int reg, ulong done)
{
	int i;

	for(i = 0; i < SYNCSPIN; i++)
		if(EXT(reg) & done)
			return 0;
	return -1;
}

int
isjitmem(void *p)
{
	ulong a = (ulong)p;

	return a >= PSRAM_MAP_BASE && a < PSRAM_MAP_BASE + 8*1024*1024;
}

/*
 * Make [p, p+n) executable and return the address to call.
 * p must be PSRAM (data bus).  The range is widened to whole cache lines:
 * the extra bytes belong to the same allocation's neighbours, whose
 * write-back is harmless.
 */
void*
jitexec(void *p, ulong n)
{
	ulong a, e, s;
	int x;

	if(!isjitmem(p) || n == 0)
		return nil;
	a = (ulong)p & ~(LINE-1);
	e = ((ulong)p + n + LINE-1) & ~(LINE-1);
	x = splhi();
	EXT(DSYNCADDR) = a;
	EXT(DSYNCSIZE) = e - a;
	EXT(DSYNCCTRL) = DWRITEBACK;
	s = syncwait(DSYNCCTRL, DDONE);
	EXT(ISYNCADDR) = a + IBUSOFF;
	EXT(ISYNCSIZE) = e - a;
	EXT(ISYNCCTRL) = IINVAL;
	s |= syncwait(ISYNCCTRL, IDONE);
	splx(x);
	if(s != 0)
		print("jitexec: cache sync timeout at %#lux+%lud\n", a, e-a);
	return (void*)((ulong)p + IBUSOFF);
}

/* The data-bus address of code returned by jitexec, to write or free it. */
void*
jitdata(void *pc)
{
	ulong a = (ulong)pc;

	if(a >= PSRAM_MAP_BASE + IBUSOFF && a < PSRAM_MAP_BASE + IBUSOFF + 8*1024*1024)
		a -= IBUSOFF;
	return (void*)a;
}

/* The instruction-bus address where PSRAM at p executes. */
ulong
jitibus(void *p)
{
	return (ulong)p + IBUSOFF;
}

/*
 * The Dis compiler (libinterp/comp-xtensa.c) raises an error when it
 * meets something it cannot compile; here that only means the module
 * stays interpreted.
 */
extern	int	xcompile(Module*, int, Modlink*);
extern	void	xcompilefailed(Module*, char*);

ulong	jitus;	/* time spent compiling */

int
compile(Module *m, int size, Modlink *ml)
{
	int r;
	ulong t0;

	t0 = clockus();
	if(waserror()){
		xcompilefailed(m, up->env->errstr);
		jitus += clockus() - t0;
		return 0;
	}
	r = xcompile(m, size, ml);
	poperror();
	t0 = clockus() - t0;
	jitus += t0;
	if(cflag > 1)
		print("jit: %s: compiled in %lud us\n", m->name, t0);
	return r;
}

/* see jitresume in trap.S */
ulong	jitfaultpc[3];	/* pc, address, cause */
extern int cflag;
extern void jitwhere(char*);

void
jitnil(void)
{
	if(cflag > 1)
		print("jit: fault at pc %#lux address %#lux cause %lud\n",
			jitfaultpc[0], jitfaultpc[1], jitfaultpc[2]);
	jitwhere(exNilref);
	error(exNilref);
}

#ifdef JITTEST
/*
 * Boot self-test: build `addi a2,a2,42; ret' in PSRAM, run it at the
 * instruction-bus alias, then overwrite it with `addi a2,a2,7; ret' in
 * place and run it again (the second call fails if the I-cache kept the
 * old line, which is what the invalidate is for).
 */
static void
emit3(uchar *p, ulong w)
{
	p[0] = w;
	p[1] = w>>8;
	p[2] = w>>16;
}

void
jittest(void)
{
	uchar *b;
	int (*f)(int);
	int r1, r2;

	b = malloc(64);
	if(b == nil || !isjitmem(b)){
		print("jittest: buffer %#p is not PSRAM, skipped\n", b);
		free(b);
		return;
	}
	emit3(b, 0x2AC222);	/* addi a2, a2, 42 */
	emit3(b+3, 0x000080);	/* ret */
	f = jitexec(b, 6);
	r1 = f(1);
	emit3(b, 0x07C222);	/* addi a2, a2, 7 */
	f = jitexec(b, 6);
	r2 = f(1);
	print("jittest: code at %#p runs at %#p: f(1)=%d (want 43), after rewrite %d (want 8): %s\n",
		b, f, r1, r2, r1 == 43 && r2 == 8 ? "ok" : "FALHOU");
	free(b);
}
#endif
