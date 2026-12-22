/*
 * Fault injection in the scheduler, the kernel processes and their stacks
 * (a kernel built with FAULTTEST=1, never a release;
 * scripts/faulttest-qemu.sh).  Prints one line per test and a last one,
 * "kerntest: all ok" or "kerntest: FAILED".
 */
#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"../port/error.h"

extern Lock	*lockwindow;
extern int	stackused(ulong*, int);
extern int	stackbroken(ulong*);

static int	nfail;

static void
check(char *what, int ok)
{
	print("kerntest: %s: %s\n", what, ok ? "ok" : "FAILED");
	if(!ok)
		nfail++;
}

static void
nap(int ms)
{
	tsleep(&up->sleep, return0, nil, ms);
}

/*
 * A low-priority process is stopped by the clock right after its
 * test-and-set, by one of higher priority that wants the same lock.
 */
static struct {
	Lock	l;
	int	lo, hi;
} lt;

static void
lockhi(void*)
{
	up->pri = PriHi;
	nap(30);
	lock(&lt.l);
	lt.hi++;
	unlock(&lt.l);
	pexit("", 0);
}

static void
locklo(void *try)
{
	lockwindow = &lt.l;
	if(try != nil)
		while(!canlock(&lt.l))
			;
	else
		lock(&lt.l);
	lt.lo++;
	unlock(&lt.l);
	pexit("", 0);
}

static void
locktest(void)
{
	kproc("lockhi", lockhi, nil, 0);
	kproc("locklo", locklo, nil, 0);
	nap(500);
	check("clock tick inside lock()", lt.lo == 1 && lt.hi == 1);
}

/* a kproc whose function returns, and one that lets an error escape */
static void
returns(void*)
{
}

static void
raises(void*)
{
	error("deliberate");
}

static void
exittest(void)
{
	int i, n;

	n = nprocs();
	for(i = 0; i < 3; i++){
		kproc("returns", returns, nil, 0);
		kproc("raises", raises, nil, 0);
	}
	nap(300);
	check("kprocs that end by mistake free their slot", nprocs() == n);
}

/* the high-water mark, its reset on reuse of the slot, and the guard */
static int	used[2], caught;

static void
deep(void *a)
{
	uchar b[4096];
	int i;

	for(i = 0; i < sizeof b; i++)
		((uchar volatile*)b)[i] = i;
	used[0] = stackused((ulong*)up->kstack, KSTACK/sizeof(ulong));
	USED(a);
	pexit("", 0);
}

static void
shallow(void*)
{
	ulong *w, v;
	int s;

	used[1] = stackused((ulong*)up->kstack, KSTACK/sizeof(ulong));
	/* as an overflow leaves it, for as long as nobody can switch */
	w = (ulong*)up->kstack;
	s = splhi();
	v = w[2];
	w[2] = 0;
	caught = stackbroken(w);
	w[2] = v;
	caught = caught && !stackbroken(w);
	splx(s);
	pexit("", 0);
}

static void
stacktest(void)
{
	kproc("deep", deep, nil, 0);
	nap(100);
	kproc("shallow", shallow, nil, 0);	/* the slot just freed */
	nap(100);
	print("kerntest: stack: deep %d, then shallow %d of %d\n", used[0], used[1], KSTACK);
	check("stack high-water mark", used[0] > 4096 && used[0] < KSTACK && used[1] > 0 && used[1] < 4096);
	check("stack guard", caught);
}

static char*
anyblock(int, Bhdr*)
{
	return nil;
}

/* a write past the end of a block breaks the next header: poolaudit sees it */
static void
heaptest(void)
{
	char *s, *t;
	ulong *p, *next, v;
	Bhdr *b;

	s = poolaudit(anyblock);
	if(s != nil)
		print("kerntest: heap: %s\n", s);
	check("heap walk", s == nil);
	p = malloc(64);
	if(p == nil){
		check("heap corruption", 0);
		return;
	}
	b = (Bhdr*)((uchar*)p - (ulong)((Bhdr*)0)->u.data);
	if(b->magic != MAGIC_A)		/* malloc's two tag words (Npadlong) */
		b = (Bhdr*)((ulong*)b - 2);
	next = (ulong*)B2NB(b);
	nap(0);
	v = splhi();
	{
		ulong m = *next;

		*next = 0x41414141;
		t = poolaudit(anyblock);
		*next = m;
	}
	splx(v);
	print("kerntest: heap: broken header: %s\n", t != nil ? t : "not seen");
	check("heap corruption", t != nil && poolaudit(anyblock) == nil);
	free(p);
}

void
kernfaulttest(void*)
{
	nap(3000);
	exittest();
	stacktest();
	heaptest();
	locktest();
	print("kerntest: %s\n", nfail == 0 ? "all ok" : "FAILED");
	pexit("", 0);
}
