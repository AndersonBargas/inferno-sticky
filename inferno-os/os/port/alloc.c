#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "interp.h"

#define left	u.s.bhl
#define right	u.s.bhr
#define fwd	u.s.bhf
#define prev	u.s.bhv
#define parent	u.s.bhp

#define RESERVED	256*1024

struct Pool
{
	char*	name;
	int	pnum;
	ulong	maxsize;
	int	quanta;
	int	chunk;
	ulong	ressize;
	ulong	cursize;
	ulong	arenasize;
	ulong	hw;
	Lock	l;
	Bhdr*	root;
	Bhdr*	chain;
	ulong	nalloc;
	ulong	nfree;
	int	nbrk;
	int	lastfree;
	int	warn;
	void	(*move)(void*, void*);
	ulong	bigmin;		/* blocks from this size get an arena each (Nobig: none) */
};

enum { Nobig = 0x7fffffff };

static
struct
{
	int	n;
	Pool	pool[MAXPOOL];
	// Lock	l;
} table = {
	4,
	{
		{ "main",  0,	 4*1024*1024, 31,  128*1024, 15*256*1024, .bigmin = Nobig },
		{ "heap",  1,	16*1024*1024, 31,  128*1024, 15*1024*1024, .bigmin = Nobig },
		{ "image", 2,	 8*1024*1024, 31, 300*1024, 15*512*1024, .bigmin = Nobig },
		{ "small", 3,	 4*1024*1024, 31,  64*1024, 15*256*1024, .bigmin = Nobig },
	}
};

Pool*	mainmem = &table.pool[0];
Pool*	heapmem = &table.pool[1];
Pool*	imagmem = &table.pool[2];

/*
 * The small blocks of the kernel's malloc live in a pool of their own.
 * In one pool, the small long-lived blocks (the lines of a Tk text, a
 * Chan, a string) landed wherever there was room at the time, and a few
 * of them were enough to hold a 64 KB arena that an app had otherwise
 * left: main reserved 2.3 MB for 1.3 MB in use.  Blocks of about the
 * same size reuse each other's holes, so the small pool stays compact,
 * and the arenas of the larger blocks empty out and go back to xalloc
 * (pooltrim).
 *
 * free() has only the pointer, and tells the pool by the size in the
 * block's header: the small pool hands out blocks of at most smallq
 * bytes (poolalloc does not round up past that there), and what malloc
 * asks of main is always larger.  So a small request is
 * never served from main, even when the small pool cannot grow.
 * smallq == 0 (the default, and boards without PSRAM) turns this off.
 * /dev/memory shows main and small as one.
 */
static Pool*	smallmem = &table.pool[3];
static ulong	smallq;		/* largest block of the small pool, header included */
static ulong	smalln;		/* largest request that fits in one */

#define	BLKSIZE(p, n)	(((n) + BHDRSIZE + (p)->quanta) & ~(p)->quanta)

/* mallocs of up to max bytes go to the small pool */
void
poolsetsmall(ulong max)
{
	smallq = max != 0 ? BLKSIZE(smallmem, max) : 0;
	smalln = max != 0 ? smallq - BHDRSIZE : 0;
}

/* the pool of a block of the kernel's malloc; v is where its tags start */
static Pool*
mallocpool(void *v)
{
	Bhdr *b;

	D2B(b, v);
	return b->size <= smallq ? smallmem : mainmem;
}

/* blocks of the main pool from this size on get an arena each (poolalloc) */
void
poolsetbig(ulong min)
{
	mainmem->bigmin = min != 0 ? min : Nobig;
}

extern ulong pooltrimmed;
static void _auditmemloc(char *, void *);
void (*auditmemloc)(char *, void *) = _auditmemloc;
static void _poolfault(void *, char *, ulong);
void (*poolfault)(void *, char *, ulong) = _poolfault;

/*	non tracing
 *
enum {
	Npadlong	= 0,
	MallocOffset = 0,
	ReallocOffset = 0
};
 *
 */

/* tracing */
enum {
	Npadlong	= 2,
	MallocOffset = 0,
	ReallocOffset = 1
};

int
memusehigh(void)
{
	return 	mainmem->cursize > mainmem->ressize ||
			heapmem->cursize > heapmem->ressize ||
			imagmem->cursize > imagmem->ressize;
}

/*
 * O heap do Dis passou de metade do tamanho maximo?  Usado pelo vmachine
 * (dis.c) para rodar uma fatia de GC mesmo fora do turno de 256 passos --
 * e' o `memlow()' do emu/port/alloc.c.
 */
int
memlow(void)
{
	return heapmem->cursize > heapmem->maxsize/2;
}

void
poolimmutable(void *v)
{
	Bhdr *b;

	D2B(b, v);
	b->magic = MAGIC_I;
}

void
poolmutable(void *v)
{
	Bhdr *b;

	D2B(b, v);
	b->magic = MAGIC_A;
	((Heap*)v)->color = mutator;
}

char*
poolname(Pool *p)
{
	return p->name;
}

Bhdr*
poolchain(Pool *p)
{
	return p->chain;
}

void
pooldel(Pool *p, Bhdr *t)
{
	Bhdr *s, *f, *rp, *q;

	if(t->parent == nil && p->root != t) {
		t->prev->fwd = t->fwd;
		t->fwd->prev = t->prev;
		return;
	}

	if(t->fwd != t) {
		f = t->fwd;
		s = t->parent;
		f->parent = s;
		if(s == nil)
			p->root = f;
		else {
			if(s->left == t)
				s->left = f;
			else
				s->right = f;
		}

		rp = t->left;
		f->left = rp;
		if(rp != nil)
			rp->parent = f;
		rp = t->right;
		f->right = rp;
		if(rp != nil)
			rp->parent = f;

		t->prev->fwd = t->fwd;
		t->fwd->prev = t->prev;
		return;
	}

	if(t->left == nil)
		rp = t->right;
	else {
		if(t->right == nil)
			rp = t->left;
		else {
			f = t;
			rp = t->right;
			s = rp->left;
			while(s != nil) {
				f = rp;
				rp = s;
				s = rp->left;
			}
			if(f != t) {
				s = rp->right;
				f->left = s;
				if(s != nil)
					s->parent = f;
				s = t->right;
				rp->right = s;
				if(s != nil)
					s->parent = rp;
			}
			s = t->left;
			rp->left = s;
			s->parent = rp;
		}
	}
	q = t->parent;
	if(q == nil)
		p->root = rp;
	else {
		if(t == q->left)
			q->left = rp;
		else
			q->right = rp;
	}
	if(rp != nil)
		rp->parent = q;
}

void
pooladd(Pool *p, Bhdr *q)
{
	int size;
	Bhdr *tp, *t;

	q->magic = MAGIC_F;

	q->left = nil;
	q->right = nil;
	q->parent = nil;
	q->fwd = q;
	q->prev = q;

	t = p->root;
	if(t == nil) {
		p->root = q;
		return;
	}

	size = q->size;

	tp = nil;
	while(t != nil) {
		if(size == t->size) {
			q->prev = t->prev;
			q->prev->fwd = q;
			q->fwd = t;
			t->prev = q;
			return;
		}
		tp = t;
		if(size < t->size)
			t = t->left;
		else
			t = t->right;
	}

	q->parent = tp;
	if(size < tp->size)
		tp->left = q;
	else
		tp->right = q;
}

void
poolsummary(void)
{
	int x = 0;
	char buf[400];

	print("\n");
	print("    cursize     maxsize       hw         nalloc       nfree      nbrk       max      name\n");

	x=poolread( buf, sizeof buf - 1, x );
	buf[x] = 0;
	putstrn(buf, x);
	print("\n");
}

/*
 * A new arena for a pool.  With FAULTTEST the next brkfail requests are
 * refused, as xalloc does when it has run dry (poolfaulttest, below).
 */
#ifdef FAULTTEST
static int brkfail;

static void*
poolbrk(Pool *p, ulong n, int zero)
{
	USED(p);
	if(brkfail > 0){
		brkfail--;
		return nil;
	}
	return xallocz(n, zero);
}

/*
 * The kernel's own allocations (mainmem) refused one by one, from
 * /dev/healthtest (health.c): the mallocfailat-th from now, and then every
 * mallocfailevery-th if that is not 0, up to mallocfailmax of them (0: no
 * limit).  smalloc tries again and gets it.
 */
int	mallocfailat, mallocfailevery, mallocfailmax, mallocfails;

static int
refused(Pool *p)
{
	int s, r;

	if(p != mainmem || mallocfailat == 0)
		return 0;
	s = splhi();
	r = mallocfailat > 0 && --mallocfailat == 0;
	if(r){
		mallocfails++;
		mallocfailat = mallocfailevery;
		if(mallocfailmax != 0 && mallocfails >= mallocfailmax)
			mallocfailat = 0;
	}
	splx(s);
	return r;
}
#else
#define	poolbrk(p, n, zero)	xallocz(n, zero)
#define	refused(p)	0
#endif

static ulong	poolreclaim(Pool*);

void*
poolalloc(Pool *p, ulong asize)
{
	Bhdr *q, *t;
	int alloc, ldr, ns, frag;
	int osize, size, big;
	Prog *prog;

	if(asize >= 1024*1024*1024)	/* for sanity and to avoid overflow */
		return nil;
	if(refused(p))
		return nil;
	if(p->cursize > p->ressize && (prog = currun()) != nil && prog->flags&Prestricted)
		return nil;
	size = asize;
	osize = size;
	size = (size + BHDRSIZE + p->quanta) & ~(p->quanta);

	ilock(&p->l);
	p->nalloc++;

	t = p->root;
	q = nil;
	/*
	 * A big block gets an arena of its own, which goes back to xalloc
	 * when the block is freed (poolfree).  Carved from a shared arena,
	 * a kernel stack or a block of compiled code held 64 KB for as long
	 * as it lived, and a big transient block split the room the small
	 * ones then settled in.
	 */
	big = size >= p->bigmin;
	if(big)
		t = nil;
	while(t) {
		if(t->size == size) {
			t = t->fwd;
			pooldel(p, t);
			t->magic = MAGIC_A;
			p->cursize += t->size;
			if(p->cursize > p->hw)
				p->hw = p->cursize;
			iunlock(&p->l);
			return B2D(t);
		}
		if(size < t->size) {
			q = t;
			t = t->left;
		}
		else
			t = t->right;
	}
	if(q != nil) {
		pooldel(p, q);
		q->magic = MAGIC_A;
		frag = q->size - size;
		/* a block of the small pool never passes smallq: free() goes by that */
		if(frag < (size>>2) && frag < 0x8000 && (p != smallmem || q->size <= smallq)) {
			p->cursize += q->size;
			if(p->cursize > p->hw)
				p->hw = p->cursize;
			iunlock(&p->l);
			return B2D(q);
		}
		/* Split */
		ns = q->size - size;
		q->size = size;
		B2T(q)->hdr = q;
		t = B2NB(q);
		t->size = ns;
		B2T(t)->hdr = t;
		pooladd(p, t);
		p->cursize += q->size;
		if(p->cursize > p->hw)
			p->hw = p->cursize;
		iunlock(&p->l);
		return B2D(q);
	}

	ns = p->chunk;
	if(size > ns || big)
		ns = size;
	ldr = p->quanta+1;

	alloc = ns+ldr+ldr;
	p->arenasize += alloc;
	if(p->arenasize > p->maxsize) {
		p->arenasize -= alloc;
		ns = p->maxsize-p->arenasize-ldr-ldr;
		ns &= ~p->quanta;
		if (ns < size) {
			if(poolcompact(p)) {
				iunlock(&p->l);
				return poolalloc(p, osize);
			}

			iunlock(&p->l);
			if(p->warn)
				return nil;
			p->warn = 1;
			if (p != mainmem || ns > 512)
				print("arena too large: %s size %d cursize %lud arenasize %lud maxsize %lud, alloc = %d\n", p->name, osize, p->cursize, p->arenasize, p->maxsize, alloc);
			return nil;
		}
		alloc = ns+ldr+ldr;
		p->arenasize += alloc;
	}

	p->nbrk++;
	t = poolbrk(p, alloc, !big);	/* malloc clears what it hands out */
	if(t == nil && poolreclaim(p) > 0)
		t = poolbrk(p, alloc, !big);
	if(t == nil) {
		/*
		 * No arena came, so none is charged: left in arenasize, each
		 * failure took a chunk off what the pool may still grow by,
		 * and after enough of them (xalloc runs dry long before the
		 * pools' limits add up) it refused to grow with memory free.
		 */
		p->arenasize -= alloc;
		p->nbrk--;
		iunlock(&p->l);
		return nil;
	}
	/* Double alignment */
	t = (Bhdr *)(((ulong)t + 7) & ~7);

	/* TBS xmerge */
	if(0 && p->chain != nil && (char*)t-(char*)B2LIMIT(p->chain)-ldr == 0){
		/* can merge chains */
		if(0)print("merging chains %p and %p in %s\n", p->chain, t, p->name);
		q = B2LIMIT(p->chain);
		q->magic = MAGIC_A;
		q->size = alloc;
		B2T(q)->hdr = q;
		t = B2NB(q);
		t->magic = MAGIC_E;
		p->chain->csize += alloc;
		p->cursize += alloc;
		iunlock(&p->l);
		poolfree(p, B2D(q));		/* for backward merge */
		return poolalloc(p, osize);
	}

	t->magic = MAGIC_E;		/* Make a leader */
	t->size = ldr;
	t->csize = ns+ldr;
	t->clink = p->chain;
	p->chain = t;
	B2T(t)->hdr = t;
	t = B2NB(t);

	t->magic = MAGIC_A;		/* Make the block we are going to return */
	t->size = size;
	B2T(t)->hdr = t;
	q = t;

	ns -= size;			/* Free the rest */
	if(ns > 0) {
		q = B2NB(t);
		q->size = ns;
		B2T(q)->hdr = q;
		pooladd(p, q);
	}
	B2NB(q)->magic = MAGIC_E;	/* Mark the end of the chunk */

	p->cursize += t->size;
	if(p->cursize > p->hw)
		p->hw = p->cursize;
	iunlock(&p->l);
	return B2D(t);
}

void
poolfree(Pool *p, void *v)
{
	Bhdr *b, *c, **l;
	int ldr;
	extern Bhdr *ptr;

	D2B(b, v);

	ilock(&p->l);
	p->nfree++;
	p->cursize -= b->size;

	c = B2NB(b);
	if(c->magic == MAGIC_F) {	/* Join forward */
		if(c == ptr)
			ptr = b;
		pooldel(p, c);
		c->magic = 0;
		b->size += c->size;
		B2T(b)->hdr = b;
	}

	c = B2PT(b)->hdr;
	if(c->magic == MAGIC_F) {	/* Join backward */
		if(b == ptr)
			ptr = c;
		pooldel(p, c);
		b->magic = 0;
		c->size += b->size;
		b = c;
		B2T(b)->hdr = b;
	}

	/* the arena of a big block, now empty: back to xalloc at once */
	if(b->size >= p->bigmin && b->size != p->chunk){
		ldr = p->quanta+1;
		c = B2PT(b)->hdr;
		if(c->magic == MAGIC_E && c->size == ldr && B2NB(c) == b &&
		   b->size == c->csize - ldr && B2NB(b)->magic == MAGIC_E){
			for(l = &p->chain; *l != nil && *l != c; l = &(*l)->clink)
				;
			if(*l == c && (p->chain != c || c->clink != nil) &&
			   xisalloc(c, c->csize + ldr)){
				*l = c->clink;
				p->arenasize -= c->csize + ldr;
				p->nbrk--;
				c->magic = 0;
				b->magic = 0;
				xfree(c);
				iunlock(&p->l);
				return;
			}
		}
	}

	pooladd(p, b);
	iunlock(&p->l);
}

void *
poolrealloc(Pool *p, void *v, ulong size)
{
	Bhdr *b;
	void *nv;
	int osize;

	if(size >= 1024*1024*1024)	/* for sanity and to avoid overflow */
		return nil;
	if(size == 0){
		poolfree(p, v);
		return nil;
	}
	SET(osize);
	if(v != nil){
		ilock(&p->l);
		D2B(b, v);
		osize = b->size - BHDRSIZE;
		iunlock(&p->l);
		if(osize >= size)
			return v;
	}
	nv = poolalloc(p, size);
	if(nv != nil && v != nil){
		memmove(nv, v, osize);
		poolfree(p, v);
	}
	return nv;
}

ulong
poolmsize(Pool *p, void *v)
{
	Bhdr *b;
	ulong size;

	if(v == nil)
		return 0;
	ilock(&p->l);
	D2B(b, v);
	size = b->size - BHDRSIZE;
	iunlock(&p->l);
	return size;
}

static ulong
poolmax(Pool *p)
{
	Bhdr *t;
	ulong size;

	ilock(&p->l);
	size = p->maxsize - p->cursize;
	t = p->root;
	if(t != nil) {
		while(t->right != nil)
			t = t->right;
		if(size < t->size)
			size = t->size;
	}
	if(size >= BHDRSIZE)
		size -= BHDRSIZE;
	iunlock(&p->l);
	return size;
}

/*
 * Heap activity counter for the idle GC gate (G3, docs/gc-options.md):
 * every allocation and every free moves this number, so a collector run
 * with no change in between is pure waste.  `Pool' is opaque outside this
 * file, hence the accessor.
 */
uvlong
poolactivity(Pool *p)
{
	if(p == nil)
		return 0;
	return (uvlong)p->nalloc + p->nfree;
}

/*
 * /dev/memtags: where the pools' memory is.  For each pool, its arenas
 * (what it took from xalloc and never gives back), what is allocated in
 * them and what is free (and the largest free block); then, for
 * mainmem, the blocks grouped by the pc of the malloc that made them
 * (the tag every malloc already records, Npadlong above), largest
 * first.  addr2line -e kernel.elf turns the pcs into functions.  The
 * walk runs with the pool locked and allocates nothing; the table is
 * allocated for the read (as static .bss it was 6 KB of DRAM).
 */
enum {
	Ntag	= 512,
	Ntagout	= 48,
};
typedef struct Memtag Memtag;
struct Memtag {
	ulong	pc;
	ulong	bytes;
	ulong	n;
};

int
poolmemtags(char *va, int count)
{
	Pool *p;
	Bhdr *bc, *ec, *b;
	ulong arena, used, nused, fr, big, pc, h, x;
	int i, j, k, n, ntag, best, lost;
	Memtag *tags;

	n = 0;
	tags = malloc(Ntag*sizeof(Memtag));
	if(tags == nil)
		return 0;
	ntag = 0;
	lost = 0;
	for(i = 0; i < table.n; i++){
		p = &table.pool[i];
		arena = used = nused = fr = big = 0;
		ilock(&p->l);
		for(bc = p->chain; bc != nil; bc = bc->clink){
			ec = B2LIMIT(bc);
			arena += bc->csize;
			for(b = bc; b < ec; b = B2NB(b)){
				if(b->size <= 0)
					break;
				switch(b->magic){
				case MAGIC_F:
					fr += b->size;
					if(b->size > big)
						big = b->size;
					break;
				case MAGIC_A:
				case MAGIC_I:
					used += b->size;
					nused++;
					if((p != mainmem && p != smallmem) || Npadlong <= MallocOffset)
						break;
					pc = ((ulong*)B2D(b))[MallocOffset];
					h = (pc>>2) % Ntag;
					for(k = 0; k < Ntag; k++){
						x = (h+k) % Ntag;
						if(tags[x].pc == pc || tags[x].n == 0)
							break;
					}
					if(k == Ntag){
						lost++;
						break;
					}
					if(tags[x].n == 0){
						tags[x].pc = pc;
						ntag++;
					}
					tags[x].bytes += b->size;
					tags[x].n++;
					break;
				}
			}
		}
		iunlock(&p->l);
		n += snprint(va+n, count-n, "%s: arenas %ludK used %ludK in %lud blocks free %ludK largest %ludK\n",
			p->name, arena/1024, used/1024, nused, fr/1024, big/1024);
	}
	n += snprint(va+n, count-n, "returned to xalloc: %ludK\n", pooltrimmed/1024);
	n += snprint(va+n, count-n, "main by malloc caller (%d callers%s):\n", ntag, lost ? ", some not counted" : "");
	for(j = 0; j < Ntagout && j < ntag; j++){
		best = -1;
		for(k = 0; k < Ntag; k++)
			if(tags[k].n != 0 && (best < 0 || tags[k].bytes > tags[best].bytes))
				best = k;
		if(best < 0)
			break;
		n += snprint(va+n, count-n, "%#.8lux %8lud %6lud\n", tags[best].pc, tags[best].bytes, tags[best].n);
		tags[best].n = 0;
	}
	free(tags);
	return n;
}

/*
 * /dev/memarenas: the arenas of the main and small pools, one a line --
 * pool, address, size, bytes in use, blocks in use, largest free block --
 * and, for an arena less than half in use, the callers with most bytes
 * there (pc:bytes:blocks; approximate when there are many callers).  It
 * shows what keeps a mostly free arena from going back to xalloc.
 */
int
poolarenas(char *va, int count)
{
	Pool *p;
	Bhdr *bc, *ec, *b;
	ulong used, nused, big, pc;
	int n, k, i, j, pi;
	enum { Few = 8 };
	struct { ulong pc, bytes, n; } top[Few];

	n = 0;
	for(pi = 0; pi < 2; pi++){
		p = pi == 0 ? mainmem : smallmem;
		ilock(&p->l);
		for(bc = p->chain; bc != nil && count-n > 400; bc = bc->clink){
			ec = B2LIMIT(bc);
			used = nused = big = 0;
			for(b = bc; b < ec; b = B2NB(b)){
				if(b->size <= 0)
					break;
				if(b->magic == MAGIC_F){
					if(b->size > big)
						big = b->size;
				}else if(b->magic == MAGIC_A || b->magic == MAGIC_I){
					used += b->size;
					nused++;
				}
			}
			n += snprint(va+n, count-n, "%s %#.8lux %7lud %7lud %5lud %7lud",
				p->name, (ulong)bc, (ulong)bc->csize, used, nused, big);
			if(used*2 <= bc->csize && nused > 0 && Npadlong > MallocOffset){
				memset(top, 0, sizeof top);
				for(b = bc; b < ec; b = B2NB(b)){
					if(b->size <= 0)
						break;
					if(b->magic != MAGIC_A && b->magic != MAGIC_I)
						continue;
					pc = ((ulong*)B2D(b))[MallocOffset];
					j = -1;
					for(i = 0; i < Few; i++){
						if(top[i].n != 0 && top[i].pc == pc){
							j = i;
							break;
						}
						if(j < 0 && top[i].n == 0)
							j = i;
					}
					if(j < 0){
						/* full: the smallest gives way to a bigger block */
						j = 0;
						for(i = 1; i < Few; i++)
							if(top[i].bytes < top[j].bytes)
								j = i;
						if(top[j].bytes >= b->size)
							continue;
						top[j].n = 0;
						top[j].bytes = 0;
					}
					top[j].pc = pc;
					top[j].bytes += b->size;
					top[j].n++;
				}
				for(k = 0; k < Few; k++)
					if(top[k].n != 0)
						n += snprint(va+n, count-n, " %#lux:%lud:%lud",
							top[k].pc, top[k].bytes, top[k].n);
			}
			n += snprint(va+n, count-n, "\n");
		}
		iunlock(&p->l);
	}
	return n;
}

int
poolread(char *va, int count, ulong offset)
{
	Pool *p, *q;
	int n, i, signed_off;

	n = 0;
	signed_off = offset;
	for(i = 0; i < table.n; i++) {
		p = &table.pool[i];
		if(p == smallmem)
			continue;	/* counted with main */
		q = p == mainmem ? smallmem : nil;
		n += snprint(va+n, count-n, "%11lud %11lud %11lud %11lud %11lud %11d %11lud %s\n",
			p->cursize + (q ? q->cursize : 0),
			p->maxsize,
			p->hw + (q ? q->hw : 0),
			p->nalloc + (q ? q->nalloc : 0),
			p->nfree + (q ? q->nfree : 0),
			p->nbrk + (q ? q->nbrk : 0),
			poolmax(p),
			p->name);

		if(signed_off > 0) {
			signed_off -= n;
			if(signed_off < 0) {
				memmove(va, va+n+signed_off, -signed_off);
				n = -signed_off;
			}
			else
				n = 0;
		}

	}
	return n;
}

/*
 * poolalloc for the kernel's malloc; n is the size with the tags.  A
 * failure injected by the health test counts for a small block too.
 */
static inline void*
mallocalloc(ulong n)
{
	if(n <= smalln){
		if(refused(mainmem))
			return nil;
		return poolalloc(smallmem, n);
	}
	return poolalloc(mainmem, n);
}

void*
malloc(ulong size)
{
	void *v;

	v = mallocalloc(size+Npadlong*sizeof(ulong));
	if(v != nil){
		if(Npadlong){
			v = (ulong*)v+Npadlong;
			setmalloctag(v, getcallerpc(&size));
			setrealloctag(v, 0);
		}
		memset(v, 0, size);
	}
	return v;
}

void*
smalloc(ulong size)
{
	void *v;

	for(;;) {
		v = mallocalloc(size+Npadlong*sizeof(ulong));
		if(v != nil)
			break;
		tsleep(&up->sleep, return0, 0, 100);
	}
	if(Npadlong){
		v = (ulong*)v+Npadlong;
		setmalloctag(v, getcallerpc(&size));
		setrealloctag(v, 0);
	}
	memset(v, 0, size);
	return v;
}

void*
mallocz(ulong size, int clr)
{
	void *v;

	v = mallocalloc(size+Npadlong*sizeof(ulong));
	if(v != nil){
		if(Npadlong){
			v = (ulong*)v+Npadlong;
			setmalloctag(v, getcallerpc(&size));
			setrealloctag(v, 0);
		}
		if(clr)
			memset(v, 0, size);
	}
	return v;
}

void
free(void *v)
{
	Bhdr *b;

	if(v != nil) {
		if(Npadlong)
			v = (ulong*)v-Npadlong;
		D2B(b, v);
		poolfree(b->size <= smallq ? smallmem : mainmem, v);
	}
}

void*
realloc(void *v, ulong size)
{
	void *nv;
	Pool *p;
	ulong osize;

	if(size == 0)
		return malloc(size);	/* temporary change until realloc calls can be checked */
	if(v != nil)
		v = (ulong*)v-Npadlong;
	if(Npadlong!=0 && size!=0)
		size += Npadlong*sizeof(ulong);
	if(v == nil)
		nv = mallocalloc(size);
	else if((p = mallocpool(v)) == mainmem)
		nv = poolrealloc(p, v, size);
	else{
		/* from the small pool: stays, or moves to where its new size belongs */
		osize = poolmsize(p, v);
		if(osize >= size)
			nv = v;
		else{
			nv = mallocalloc(size);
			if(nv != nil){
				memmove(nv, v, osize);
				poolfree(p, v);
			}
		}
	}
	if(nv != nil) {
		nv = (ulong*)nv+Npadlong;
		setrealloctag(nv, getcallerpc(&v));
		if(v == nil)
			setmalloctag(v, getcallerpc(&v));
	}
	return nv;
}

void
setmalloctag(void *v, ulong pc)
{
	ulong *u;

	USED(v);
	USED(pc);
	if(Npadlong <= MallocOffset || v == nil)
		return;
	u = v;
	u[-Npadlong+MallocOffset] = pc;
}

ulong
getmalloctag(void *v)
{
	USED(v);
	if(Npadlong <= MallocOffset)
		return ~0;
	return ((ulong*)v)[-Npadlong+MallocOffset];
}

void
setrealloctag(void *v, ulong pc)
{
	ulong *u;

	USED(v);
	USED(pc);
	if(Npadlong <= ReallocOffset || v == nil)
		return;
	u = v;
	u[-Npadlong+ReallocOffset] = pc;
}

ulong
getrealloctag(void *v)
{
	USED(v);
	if(Npadlong <= ReallocOffset)
		return ((ulong*)v)[-Npadlong+ReallocOffset];
	return ~0;
}

ulong
msize(void *v)
{
	if(v == nil)
		return 0;
	v = (ulong*)v-Npadlong;
	return poolmsize(mallocpool(v), v)-Npadlong*sizeof(ulong);
}

void*
calloc(ulong n, ulong szelem)
{
	return malloc(n*szelem);
}

void
pooldump(Bhdr *b, int d, int c)
{
	Bhdr *t;

	if(b == nil)
		return;

	print("%.8lux %.8lux %.8lux %c %4d %lud (f %.8lux p %.8lux)\n",
		b, b->left, b->right, c, d, b->size, b->fwd, b->prev);
	d++;
	for(t = b->fwd; t != b; t = t->fwd)
		print("\t%.8lux %.8lux %.8lux\n", t, t->prev, t->fwd);
	pooldump(b->left, d, 'l');
	pooldump(b->right, d, 'r');
}

void
poolshow(void)
{
	int i;

	for(i = 0; i < table.n; i++) {
		print("Arena: %s root=%.8lux\n", table.pool[i].name, table.pool[i].root);
		pooldump(table.pool[i].root, 0, 'R');
	}
}

/* Ajusta o tamanho do chunk de crescimento.  Cada chunk e' uma chamada a
 * xalloc; com maxsize pequeno (ESP32-S3 sem PSRAM) o default de 128 KB
 * fragmenta a arena e impede alocacoes de outros pools. */
void
poolsetchunk(Pool *p, int chunk)
{
	p->chunk = chunk;
}

void
poolsetcompact(Pool *p, void (*move)(void*, void*))
{
	p->move = move;
}

int
poolcompact(Pool *pool)
{
	Bhdr *base, *limit, *ptr, *end, *next;
	int compacted, nb;

	if(pool->move == nil || pool->lastfree == pool->nfree)
		return 0;

	pool->lastfree = pool->nfree;

	base = pool->chain;
	ptr = B2NB(base);	/* First Block in arena has clink */
	limit = B2LIMIT(base);
	compacted = 0;

	pool->root = nil;
	end = ptr;
	while(base != nil) {
		next = B2NB(ptr);
		if(ptr->magic == MAGIC_A || ptr->magic == MAGIC_I) {
			if(ptr != end) {
				memmove(end, ptr, ptr->size);
				pool->move(B2D(ptr), B2D(end));
				compacted = 1;
			}
			end = B2NB(end);
		}
		if(next >= limit) {
			nb = (uchar*)limit - (uchar*)end;
			if(nb > 0){
				if(nb < pool->quanta+1)
					panic("poolcompact: leftover too small\n");
				end->size = nb;
				B2T(end)->hdr = end;
				pooladd(pool, end);
			}
			base = base->clink;
			if(base == nil)
				break;
			ptr = B2NB(base);
			end = ptr;	/* could do better by copying between chains */
			limit = B2LIMIT(base);
		} else
			ptr = next;
	}

	return compacted;
}

void
poolsize(Pool *p, int max, int contig)
{
	void *x;

	p->maxsize = max;
	if(max == 0)
		p->ressize = max;
	else if(max < RESERVED)
		p->ressize = max;
	else
		p->ressize = max-RESERVED;
	if (contig && max > 0) {
		p->chunk = max-1024;
		x = poolalloc(p, p->chunk);
		if(x == nil)
			panic("poolsize: don't have %d bytes\n", p->chunk);
		poolfree(p, x);
		p->hw = 0;
	}
}

static void
_poolfault(void *v, char *msg, ulong c)
{
	setpanic();
	auditmemloc(msg, v);
	panic("%s %lux (from %lux/%lux)", msg, v, getcallerpc(&v), c);
}

static void
dumpvl(char *msg, ulong *v, int n)
{
	int i, l;

	l = print("%s at %p: ", msg, v);
	for(i = 0; i < n; i++) {
		if(l >= 60) {
			print("\n");
			l = print("    %p: ", v);
		}
		l += print(" %lux", *v++);
	}
	print("\n");
	USED(l);
}

static void
corrupted(char *str, char *msg, Pool *p, Bhdr *b, void *v)
{
	print("%s(%p): pool %s CORRUPT: %s at %p'%lud(magic=%lux)\n",
		str, v, p->name, msg, b, b->size, b->magic);
	dumpvl("bad Bhdr", (ulong *)((ulong)b & ~3)-4, 10);
}

static void
_auditmemloc(char *str, void *v)
{
	Pool *p;
	Bhdr *bc, *ec, *b, *nb, *fb = nil;
	char *fmsg, *msg;
	ulong fsz;

	SET(fsz, fmsg);
	for (p = &table.pool[0]; p < &table.pool[nelem(table.pool)]; p++) {
		ilock(&p->l);
		for (bc = p->chain; bc != nil; bc = bc->clink) {
			if (bc->magic != MAGIC_E) {
				iunlock(&p->l);
				corrupted(str, "chain hdr!=MAGIC_E", p, bc, v);
				goto nextpool;
			}
			ec = B2LIMIT(bc);
			if (((Bhdr*)v >= bc) && ((Bhdr*)v < ec))
				goto found;
		}
		iunlock(&p->l);
nextpool:	;
	}
	print("%s: %lux not in pools\n", str, v);
	return;

found:
	for (b = bc; b < ec; b = nb) {
		switch(b->magic) {
		case MAGIC_F:
			msg = "free blk";
			break;
		case MAGIC_I:
			msg = "immutable block";
			break;
		case MAGIC_A:
			msg = "block";
			break;
		default:
			if (b == bc && b->magic == MAGIC_E) {
				msg = "pool hdr";
				break;
			}
			iunlock(&p->l);
			corrupted(str, "bad magic", p, b, v);
			goto badchunk;
		}
		if (b->size <= 0 || (b->size & p->quanta)) {
			iunlock(&p->l);
			corrupted(str, "bad size", p, b, v);
			goto badchunk;
		}
		if (fb != nil)
			break;
		nb = B2NB(b);
		if ((Bhdr*)v < nb) {
			fb = b;
			fsz = b->size;
			fmsg = msg;
		}
	}
	iunlock(&p->l);
	if (b >= ec) {
		if (b > ec)
			corrupted(str, "chain size mismatch", p, b, v);
		else if (b->magic != MAGIC_E)
			corrupted(str, "chain end!=MAGIC_E", p, b, v);
	}
badchunk:
	if (fb != nil) {
		print("%s: %lux in %s:", str, v, p->name);
		if (fb == v)
			print(" is %s '%lux\n", fmsg, fsz);
		else
			print(" in %s at %lux'%lux\n", fmsg, fb, fsz);
		dumpvl("area", (ulong *)((ulong)v & ~3)-4, 20);
	}
}

char *
poolaudit(char*(*audit)(int, Bhdr *))
{
	Pool *p;
	Bhdr *bc, *ec, *b;
	char *r = nil;

	for (p = &table.pool[0]; p < &table.pool[nelem(table.pool)]; p++) {
		ilock(&p->l);
		for (bc = p->chain; bc != nil; bc = bc->clink) {
			if (bc->magic != MAGIC_E) {
				iunlock(&p->l);
				return "bad chain hdr";
			}
			ec = B2LIMIT(bc);
			for (b = bc; b < ec; b = B2NB(b)) {
				if (b->size <= 0 || (b->size & p->quanta))
					r = "bad size in bhdr";
				else
					switch(b->magic) {
					case MAGIC_E:
						if (b != bc) {
							r = "unexpected MAGIC_E";
							break;
						}
					case MAGIC_F:
					case MAGIC_A:
					case MAGIC_I:
						r = audit(p->pnum, b);
						break;
					default:
						r = "bad magic";
					}
				if (r != nil) {
					iunlock(&p->l);
					return r;
				}
			}
			if (b != ec || b->magic != MAGIC_E) {
				iunlock(&p->l);
				return "bad chain ending";
			}
		}
		iunlock(&p->l);
	}
	return r;
}

/*
 * Give back to xalloc the arenas that have become entirely free.  A pool
 * only ever grew: after a peak (a big image decoded, an app closed) the
 * free arenas stayed with that pool and the others could not use them.
 * One free arena of at most a chunk stays with each pool, so that a pool
 * working near an arena boundary does not xalloc and zero 64 KB on every
 * turn (keep); anything above that is released.
 *
 * Called by the garbage collector when a sweep ends (rungc): between
 * slices it keeps pointers into the heap pool's arenas, at that point it
 * holds none.  At most once a second.
 */
static ulong
pooltrim1(Pool *p, int keep)
{
	Bhdr *bc, *b, **l;
	ulong got, total;
	int ldr;

	got = 0;
	ldr = p->quanta+1;
	ilock(&p->l);
	l = &p->chain;
	while((bc = *l) != nil){
		b = B2NB(bc);
		if(bc->magic != MAGIC_E || bc->size != ldr ||
		   b->magic != MAGIC_F || b->size != bc->csize - ldr ||
		   B2NB(b)->magic != MAGIC_E){
			l = &bc->clink;
			continue;
		}
		total = bc->csize + ldr;
		if(p->chain == bc && bc->clink == nil)
			break;		/* never the last one: rungc walks the chain */
		if((keep && b->size <= p->chunk) || !xisalloc(bc, total)){
			keep = 0;
			l = &bc->clink;
			continue;
		}
		pooldel(p, b);
		*l = bc->clink;
		p->arenasize -= total;
		p->nbrk--;
		bc->magic = 0;
		b->magic = 0;
		xfree(bc);
		got += total;
	}
	iunlock(&p->l);
	return got;
}

ulong	pooltrimmed;		/* bytes returned so far (/dev/memtags) */

void
pooltrim(void)
{
	static ulong last;
	ulong now;
	int i;

	now = MACHP(0)->ticks;
	if(TK2MS(now - last) < 1000)
		return;
	last = now;
	for(i = 0; i < table.n; i++)
		pooltrimmed += pooltrim1(&table.pool[i], 1);
}

/*
 * xalloc has nothing left for pool p, which is locked: take the free arenas
 * of the others, all of them, the small pool's included.  pooltrim may have
 * left them there: it runs at most once a second, and when the machine goes
 * idle, not again until the next time.  Not the heap's: the collector may
 * hold pointers into it.  The big blocks of main need none of this: their
 * arenas go back to xalloc when they are freed (poolfree).
 */
static ulong
poolreclaim(Pool *p)
{
	ulong got;
	int i;

	got = 0;
	for(i = 0; i < table.n; i++)
		if(&table.pool[i] != p && &table.pool[i] != heapmem)
			got += pooltrim1(&table.pool[i], 0);
	pooltrimmed += got;
	return got;
}

void
poolinit(void)
{
	debugkey('m', "memory pools", poolsummary, 0);
}

#ifdef FAULTTEST
/*
 * Boot self-test (make FAULTTEST=1): a pool whose arena request is
 * refused must be left as it was, and grow again once there is memory.
 *
 *	1. Nfail refused growths in a row;
 *	2. one more with the arena cut short by the pool's limit;
 *	3. one refused by xalloc itself, with all its memory taken;
 *	4. the memory given back: the pool must now grow.
 *
 * Before the fix each refusal stayed in arenasize, and step 4 failed
 * with "arena too large".
 */
enum {
	Tsize	= 512*1024,	/* larger than any free block this early */
	Tfail	= 64,
	Thog	= 128*1024,
	Nhog	= 256,
};

static int
poolsame(Pool *p, char *what, ulong arena, int nbrk)
{
	if(p->arenasize == arena && p->nbrk == nbrk)
		return 1;
	print("pooltest: %s: %s: arenasize %lud -> %lud, nbrk %d -> %d: FAILED\n",
		p->name, what, arena, p->arenasize, nbrk, p->nbrk);
	return 0;
}

static void
tfree(Pool *p, void *v)
{
	if(v != nil)
		poolfree(p, v);
}

static int
poolfault1(Pool *p)
{
	static void *hog[Nhog];
	ulong arena, maxsize;
	int i, nbrk, chunk, nhog, ok;
	void *v;

	arena = p->arenasize;
	nbrk = p->nbrk;
	if(p->maxsize < arena + 2*Tsize){
		print("pooltest: %s: limit %lud too small, skipped\n", p->name, p->maxsize);
		return 1;
	}
	ok = 1;

	brkfail = Tfail;
	for(i = 0; i < Tfail; i++){
		v = poolalloc(p, Tsize);
		if(v != nil){
			/* a free block that large: nothing was asked of xalloc */
			tfree(p, v);
			brkfail = 0;
			print("pooltest: %s: has %d bytes free, skipped\n", p->name, Tsize);
			return 1;
		}
	}
	ok &= poolsame(p, "refused growth", arena, nbrk);

	chunk = p->chunk;
	maxsize = p->maxsize;
	p->chunk = 2*Tsize;
	p->maxsize = p->arenasize + Tsize + 4096;
	brkfail = 1;
	v = poolalloc(p, Tsize);
	p->chunk = chunk;
	p->maxsize = maxsize;
	if(v != nil || brkfail != 0){
		print("pooltest: %s: capped growth was not refused: FAILED\n", p->name);
		brkfail = 0;
		ok = 0;
	}
	tfree(p, v);
	ok &= poolsame(p, "refused capped growth", arena, nbrk);

	for(nhog = 0; nhog < Nhog; nhog++)
		if((hog[nhog] = xallocz(Thog, 0)) == nil)
			break;
	v = poolalloc(p, Tsize);
	if(v != nil || nhog == Nhog){
		print("pooltest: %s: xalloc still had memory after %d KB\n", p->name, nhog*(Thog/1024));
		tfree(p, v);
	}else
		ok &= poolsame(p, "xalloc out of memory", arena, nbrk);
	while(nhog > 0)
		xfree(hog[--nhog]);

	v = poolalloc(p, Tsize);
	if(v == nil){
		print("pooltest: %s: no growth with the memory back (arenasize %lud, limit %lud): FAILED\n",
			p->name, p->arenasize, p->maxsize);
		ok = 0;
	}else if(p->nbrk != nbrk+1 || p->arenasize <= arena){
		print("pooltest: %s: grew without an arena: FAILED\n", p->name);
		ok = 0;
	}
	tfree(p, v);
	if(ok)
		print("pooltest: %s: ok (%d refusals, arenasize %lud, nbrk %d)\n",
			p->name, Tfail+2, arena, nbrk);
	return ok;
}

/*
 * With xalloc dry, a free arena of main must serve another pool.  The sizes
 * are above what the tests before leave free in the pools.  The block is
 * taken as main took it before poolsetbig: with an arena of its own it would
 * go straight back to xalloc when freed, and nothing would be tested.
 */
static int
poolreclaimtest(void)
{
	static void *hog[Nhog];
	void *v, *h;
	ulong bigmin;
	int nhog, ok;

	bigmin = mainmem->bigmin;
	mainmem->bigmin = Nobig;
	v = poolalloc(mainmem, 3*Tsize);
	mainmem->bigmin = bigmin;
	if(v == nil){
		print("pooltest: reclaim: no memory for it: FAILED\n");
		return 0;
	}
	for(nhog = 0; nhog < Nhog; nhog++)
		if((hog[nhog] = xallocz(Thog, 0)) == nil)
			break;
	h = poolalloc(imagmem, 2*Tsize);
	ok = h == nil;		/* else it had room, and nothing is tested */
	tfree(imagmem, h);
	mainmem->bigmin = Nobig;
	poolfree(mainmem, v);
	mainmem->bigmin = bigmin;
	h = poolalloc(imagmem, 2*Tsize);
	if(h == nil)
		ok = 0;
	tfree(imagmem, h);
	while(nhog > 0)
		xfree(hog[--nhog]);
	print("pooltest: reclaim: %s\n", ok ? "ok" : "FAILED");
	return ok;
}

/*
 * The same for the small pool: the arenas that a burst of small blocks left
 * free must serve another pool.  Blocks and hogs are chained through their
 * first word; xalloc is taken down to pieces smaller than what is asked.
 * The one who asks is main, for a block that gets an arena of its own: that
 * never comes from what the pool has free, whatever the tests before left.
 */
static int
poolreclaimsmall(void)
{
	enum {
		Tblk	= 64,
		Tbig	= 48*1024,	/* fits in one arena of the small pool */
		Tfine	= 4*1024,
	};
	void **v, **blks, **hogs, *h;
	ulong bigmin;
	int nbrk, ok;

	if(smallq == 0){
		print("pooltest: reclaim small: no small pool, skipped\n");
		return 1;
	}
	ok = 1;
	blks = nil;
	nbrk = smallmem->nbrk;
	while(smallmem->nbrk < nbrk+2){
		if((v = poolalloc(smallmem, Tblk)) == nil){
			print("pooltest: reclaim small: no memory for it: FAILED\n");
			ok = 0;
			break;
		}
		*v = blks;
		blks = v;
	}
	poolreclaim(heapmem);		/* what main, image and small hold free */
	hogs = nil;
	while((v = xallocz(Thog, 0)) != nil || (v = xallocz(Tfine, 0)) != nil){
		*v = hogs;
		hogs = v;
	}
	bigmin = mainmem->bigmin;
	mainmem->bigmin = Tfine;
	h = poolalloc(mainmem, Tbig);
	if(h != nil){
		print("pooltest: reclaim small: xalloc still had memory: FAILED\n");
		ok = 0;
	}
	tfree(mainmem, h);
	while((v = blks) != nil){
		blks = *v;
		poolfree(smallmem, v);
	}
	h = poolalloc(mainmem, Tbig);
	if(h == nil)
		ok = 0;
	tfree(mainmem, h);
	mainmem->bigmin = bigmin;
	while((v = hogs) != nil){
		hogs = *v;
		xfree(v);
	}
	print("pooltest: reclaim small: %s\n", ok ? "ok" : "FAILED");
	return ok;
}

void
poolfaulttest(void)
{
	int i, ok;

	ok = 1;
	for(i = 0; i < table.n; i++){
		poolreclaim(&table.pool[i]);	/* or a refused arena comes from here */
		ok &= poolfault1(&table.pool[i]);
	}
	ok &= poolreclaimtest();
	ok &= poolreclaimsmall();
	print("pooltest: %s\n", ok ? "all ok" : "FAILED");
}
#endif
