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

/*
 * Interrupts nested in the clock's, deep in the stack: the hook, called at
 * interrupt level, lets the next tick in.  The interrupted loop must not
 * notice, and the stack must hold.
 */
enum {
	Nest	= 3,
	Deep	= 40,		/* calls of about 100 bytes */
};
void	(*volatile tickhook)(void);	/* clock.c */
static Proc	*volatile nestproc;
static volatile int	nestdepth, nestmax;
static int	nestedsum, nestused;

static void
nesttick(void)
{
	int n;

	if(up != nestproc || nestdepth >= Nest)
		return;
	n = ++nestdepth;
	if(n > nestmax)
		nestmax = n;
	if(n < Nest){
		spllo();
		while(nestmax == n)
			;
		splhi();
	}
	if(n == 1)
		nestproc = nil;		/* once */
	nestdepth--;
}

/* the same n steps, again and again until the interrupts have nested */
static ulong
churn(int n)
{
	ulong a, b, c, d, v;
	int i, first;

	first = 1;
	v = 0;
	do{
		a = 1; b = 2; c = 3; d = 5;
		for(i = 0; i < n; i++){
			a = a*69069 + b;
			b ^= c >> 3;
			c += d ^ a;
			d = d<<7 | d>>25;
		}
		a ^= b ^ c ^ d;
		if(first)
			v = a;
		else if(a != v)
			return ~v;
		first = 0;
	}while(nestproc != nil);
	return v;
}

static ulong
nestdeep(int n)
{
	volatile ulong b[16];
	ulong v;
	int i;

	for(i = 0; i < nelem(b); i++)
		b[i] = n*i;
	v = n == 0 ? churn(20000) : nestdeep(n-1);
	for(i = 0; i < nelem(b); i++)
		if(b[i] != n*i)
			return ~v;
	return v;
}

static void
nester(void*)
{
	ulong v;
	int plain;

	v = nestdeep(Deep);
	plain = stackused((ulong*)up->kstack, KSTACK/sizeof(ulong));
	nestproc = up;
	tickhook = nesttick;
	nestedsum = nestdeep(Deep) == v;
	tickhook = nil;
	nestused = stackused((ulong*)up->kstack, KSTACK/sizeof(ulong));
	print("kerntest: %d clock interrupts nested, %d calls deep: %d bytes, %d more than none\n",
		nestmax, Deep, nestused, nestused-plain);
	pexit("", 0);
}

static void
nesttest(void)
{
	int n, size;

	kproc("nester", nester, nil, 0);
	nap(1000);
	check("nested interrupts, deep in the stack",
		nestmax == Nest && nestedsum && nestused > Deep*64 && nestused < KSTACK);
	n = bootstackused(&size);
	print("kerntest: boot stack: %d of %d\n", n, size);
	check("boot stack", n > 0 && n < size && !bootstackbroken());
}

/*
 * A tick that wakes a process of higher priority switches to it at its
 * end, not in the middle: what is left of the handler would run with
 * interrupts on, and the watchdog's check in there reset the machine.
 */
extern int	tickopen;	/* clock.c */
static volatile int	wakes;

static void
waker(void *a)
{
	USED(a);
	setpri(PriHi);
	while(wakes < 50){
		nap(10);
		wakes++;
	}
	pexit("", 0);
}

static void
ticktest(void)
{
	uvlong t;

	tickopen = 0;
	kproc("waker", waker, nil, 0);
	nap(100);		/* it takes its priority */
	/* busy, so that the tick is what lets the waker run */
	t = perfnowus();
	while(wakes < 50 && perfnowus() - t < 5000000)
		;
	print("kerntest: %d wakeups by the tick, %d with the rest of it open to interrupts\n",
		wakes, tickopen);
	check("a tick ends before it switches", wakes == 50 && tickopen == 0);
}

/*
 * What the guards cost, next to a process switch.  With ICOUNT=2 in
 * scripts/runqemu.sh one guest instruction takes 4 ns, so these are
 * instructions; without it they only say the order.
 */
static void
costtest(void)
{
	enum { N = 5000 };
	uvlong t0, t1, t2, t3;
	int i;

	t0 = perfnowus();
	for(i = 0; i < N; i++)
		stackcheck(up);
	t1 = perfnowus();
	for(i = 0; i < N; i++)
		sched();		/* to itself: nobody else is ready */
	t2 = perfnowus();
	for(i = 0; i < 50; i++)
		stackused((ulong*)up->kstack, KSTACK/sizeof(ulong));
	t3 = perfnowus();
	print("kerntest: cost: stackcheck %lud ns, switch %lud ns, stackused %lud ns\n",
		(ulong)((t1-t0)*1000/N), (ulong)((t2-t1)*1000/N), (ulong)((t3-t2)*1000/50));
}

/*
 * With the table full (appl/test/procfull.b) nobody runs the Dis VM.  A
 * kernel process that ends then must leave its slot to an interpreter.
 * No step of the VM shows it (a step that blocks has not ended).
 */
extern ulong	dissteps;
static volatile int	given;
static ulong	givensteps;

static void
giveslot(void*)
{
	int n;

	for(n = 0; n < 10; n++){
		nap(50);
		if(nprocs() < conf.nproc || dissteps != givensteps)
			n = 0;
		givensteps = dissteps;
	}
	given = 1;
	pexit("", 0);
}

static void
slottest(void*)
{
	while(!given)
		nap(50);
	nap(300);
	/* the VM took it, ran a process that blocked, and the table is full again */
	check("the slot of a dead process goes to the VM", nprocs() == conf.nproc);
	pexit("", 0);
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
	nesttest();
	ticktest();
	costtest();
	locktest();
	print("kerntest: %s\n", nfail == 0 ? "all ok" : "FAILED");
	kproc("giveslot", giveslot, nil, 0);	/* they wait for procfull */
	kproc("slottest", slottest, nil, 0);
	pexit("", 0);
}
