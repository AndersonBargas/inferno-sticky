/*
 * Test of libmemdraw/draw.c on the host: see test-draw.sh.
 *
 * Draws random images on random images and hashes every byte of what comes
 * out, the padding of the lines and the bytes around the image included.
 * The hashes in fmts[] are those of the draw.c before its loops were made
 * faster (the one of Inferno), so a pixel that changes in any format,
 * operator, clipping, alignment or overlap shows.
 *
 *	test [-v] [first [n]]
 *
 * -v prints one line per case, to diff the output of two versions.
 */
#include "lib9.h"
#include "draw.h"
#include "memdraw.h"
#include "pool.h"

extern int printf(const char*, ...);
extern void exit(int);
extern ulong* wordaddr(Memimage*, Point);

enum {
	Ncase	= 600000,
	Arena	= 1<<20,
	Guard	= 64,
};

/* what draw.c and its friends take from the kernel */
static u64int arena[Arena/8];
static ulong used, base;
static struct { int x; } image;
Pool *imagmem = (Pool*)&image;

void* k_memmove(void *a, void *b, ulong n) { return __builtin_memmove(a, b, (unsigned long)n); }
void* k_memset(void *a, int c, ulong n) { return __builtin_memset(a, c, (unsigned long)n); }
char* poolname(Pool *p) { USED(p); return "test"; }
void poolsetcompact(Pool *p, void (*f)(void*, void*)) { USED(p); USED(f); }
int print(char *fmt, ...) { USED(fmt); return 0; }
int iprint(char *fmt, ...) { USED(fmt); return 0; }
void werrstr(char *fmt, ...) { USED(fmt); }
int fmtinstall(int c, int (*f)(Fmt*)) { USED(c); USED(f); return 0; }
int _ifmt(Fmt *f) { USED(f); return 0; }
int fmtprint(Fmt *f, char *fmt, ...) { USED(f); USED(fmt); return 0; }
int _tas(int *p) { int o = *p; *p = 1; return o; }
int hwdraw(Memdrawparam *p) { USED(p); return 0; }

void
_assert(char *s)
{
	printf("test-draw: assert failed: %s\n", s);
	exit(1);
}

/* the images: an arena that is emptied after every case */
void*
poolalloc(Pool *p, ulong n)
{
	uchar *a;

	USED(p);
	n = (n + 2*Guard + 7) & ~7;
	if(used+n > Arena)
		_assert("arena");
	a = (uchar*)arena + used;
	used += n;
	k_memset(a, 0xA5, n);
	return a + Guard;
}

/* the buffers of draw.c grow and stay */
void*
k_mallocz(ulong n, int clr)
{
	void *p;

	USED(clr);
	p = __builtin_malloc((unsigned long)n);
	if(p != nil)
		k_memset(p, clr ? 0 : 0x5A, n);
	return p;
}
void* k_malloc(ulong n) { return k_mallocz(n, 1); }
void k_free(void *p) { __builtin_free(p); }
void poolfree(Pool *p, void *a) { USED(p); USED(a); }

static u32int seed;

static u32int
rnd(void)
{
	seed ^= seed<<13;
	seed ^= seed>>17;
	seed ^= seed<<5;
	return seed;
}

static int
nrnd(int n)
{
	return (rnd()>>4) % n;
}

static struct {
	char	*name;
	ulong	chan;
	u32int	want;	/* the hash of its cases */
	u32int	got;
} fmts[] = {
	{ "k1",		GREY1,	0x271b54e8 },
	{ "k2",		GREY2,	0x49469acf },
	{ "k4",		GREY4,	0x17af83da },
	{ "k8",		GREY8,	0x2390c963 },
	{ "m8",		CMAP8,	0x8b072d4a },
	{ "x1r5g5b5",	RGB15,	0x2ae78c1e },
	{ "r5g6b5",	RGB16,	0xb40904fb },
	{ "r8g8b8",	RGB24,	0xab688eb9 },
	{ "r8g8b8a8",	RGBA32,	0x379a7b5d },
	{ "a8r8g8b8",	ARGB32,	0x6940c580 },
	{ "x8r8g8b8",	XRGB32,	0x315682e8 },
	{ "k8a8",	CHAN2(CGrey, 8, CAlpha, 8),	0xc3b6ecac },
	{ "a8k8",	CHAN2(CAlpha, 8, CGrey, 8),	0xccb955c3 },
	{ "r4g4b4a4",	CHAN4(CRed, 4, CGreen, 4, CBlue, 4, CAlpha, 4),	0xbade0805 },
};

/* pixels as a glyph or a photograph has them: runs of all and nothing too */
static void
fill(Memimage *i)
{
	uchar *p, *e;
	int how;

	p = i->data->bdata;
	e = p + 4*i->width*Dy(i->r);
	how = nrnd(3);
	for(; p < e; p++)
		switch(how){
		case 0:
			*p = rnd()>>8;
			break;
		case 1:
			*p = (rnd()&0x300) ? 0 : rnd()>>8;
			break;
		case 2:
			*p = (rnd()&0x700) ? 0xFF : rnd()>>8;
			break;
		}
}

static Memimage*
mkimage(ulong chan, int wid, int ht, int repl)
{
	Memimage *i;
	Rectangle r;

	r.min = Pt(nrnd(24)-8, nrnd(8)-4);
	r.max = addpt(r.min, Pt(wid, ht));
	i = allocmemimage(r, chan);
	if(i == nil)
		_assert("allocmemimage");
	fill(i);
	if(repl){
		i->flags |= Frepl;
		i->clipr = Rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF);
	}
	if(nrnd(8) == 0 && wid > 4 && ht > 4)
		i->clipr = insetrect(r, nrnd(3));
	return i;
}

static Memimage*
operand(ulong chan, int wid, int ht)
{
	switch(nrnd(6)){
	case 0:
		return mkimage(chan, 1, 1, 1);
	case 1:
		return mkimage(chan, 1+nrnd(20), 1+nrnd(20), 1);
	default:
		return mkimage(chan, wid+nrnd(24), ht+nrnd(4), 0);
	}
}

static Point
within(Memimage *i)
{
	return addpt(i->r.min, Pt(nrnd(12)-2, nrnd(4)-1));
}

static u32int
hash(u32int h, Memimage *i)
{
	uchar *p, *e;

	p = i->data->bdata - 8 - Guard;
	e = i->data->bdata + 4*i->width*Dy(i->r) + Guard;
	p += 16;	/* not the addresses in base[] */
	for(; p < e; p++){
		if(p == i->data->bdata - 8)
			p += 8;
		h = (h ^ *p) * 16777619;
	}
	return h;
}

static void
onecase(int n, int verbose)
{
	static int opt[] = { SoverD, SoverD, SoverD, SoverD, S };
	Memimage *dst, *src, *mask;
	Rectangle r;
	Point p0, p1;
	int f, sf, mf, op, wid, ht;
	u32int h;

	seed = 2463534242U ^ (n*2654435761U);
	if(seed == 0)
		seed = 1;
	rnd();
	rnd();
	used = base;

	f = nrnd(3) == 0 ? 3 : nrnd(nelem(fmts));
	sf = nrnd(4) == 0 ? f : nrnd(nelem(fmts));
	mf = nrnd(4) == 0 ? 0 : nrnd(nelem(fmts));
	wid = 1 + nrnd(nrnd(4) == 0 ? 90 : 20);
	ht = 1 + nrnd(12);
	op = nrnd(3) == 0 ? nrnd(Ncomp) : opt[nrnd(nelem(opt))];

	dst = mkimage(fmts[f].chan, wid+nrnd(8), ht+nrnd(3), 0);
	src = nil;
	mask = nil;
	switch(nrnd(9)){
	case 8:		/* a letter on its way to the font's cache */
		sf = f = nrnd(3);
		used = base;
		dst = mkimage(fmts[f].chan, wid+nrnd(8), ht+nrnd(3), 0);
		mask = memopaque;
		op = nrnd(2) ? S : SoverD;
		break;
	case 0:		/* a letter, 1 bit */
	case 1:
		src = mkimage(fmts[sf].chan, 1, 1, 1);
		mask = mkimage(GREY1, wid+nrnd(40), ht+nrnd(4), 0);
		break;
	case 2:		/* a letter, antialiased */
		src = mkimage(fmts[sf].chan, 1, 1, 1);
		mask = mkimage(fmts[1+nrnd(3)].chan, wid+nrnd(40), ht+nrnd(4), 0);
		break;
	case 3:		/* a picture, a fill or a scroll */
		mask = memopaque;
		break;
	}
	if(src == nil)
		src = nrnd(5) == 0 ? dst : operand(fmts[sf].chan, wid, ht);
	if(mask == nil)
		switch(nrnd(12)){
		case 0:
			mask = src;
			break;
		case 1:
			mask = memopaque;
			break;
		default:
			mask = operand(fmts[mf].chan, wid, ht);
			break;
		}
	r.min = addpt(dst->r.min, Pt(nrnd(10)-2, nrnd(4)-1));
	r.max = addpt(r.min, Pt(wid, ht));
	p0 = within(src);
	p1 = nrnd(3) == 0 ? p0 : within(mask);

	/*
	 * With both x8r8g8b8 these operators read past the end of `ones'
	 * for the alpha the destination does not have (alphacalc2810 and
	 * alphacalc3679): what they draw depends on what the linker put there.
	 */
	if(dst->chan == XRGB32 && src->chan == XRGB32)
		switch(op){
		case SoutD:
		case SinD:
		case DxorS:
		case DatopS:
		case DoverS:
		case SatopD:
			op = SoverD;
		}

	memimagedraw(dst, r, src, p0, mask, p1, op);
	h = hash(2166136261U, dst);
	if(verbose)
		printf("%d %08x %s <- %s, mask %s, op %d, %dx%d%s\n", n, h,
			fmts[f].name, src == dst ? "itself" : src->chan == fmts[sf].chan ? fmts[sf].name : "?",
			mask == memopaque ? "opaque" : mask == src ? "source" : "image",
			op, wid, ht, src->flags&Frepl ? " repl" : "");
	fmts[f].got = (fmts[f].got ^ h) * 16777619;
}

int
main(int argc, char **argv)
{
	int i, first, n, verbose, bad;

	verbose = 0;
	if(argc > 1 && strcmp(argv[1], "-v") == 0){
		verbose = 1;
		argc--;
		argv++;
	}
	first = argc > 1 ? atoi(argv[1]) : 0;
	n = argc > 2 ? atoi(argv[2]) : argc > 1 ? 1 : Ncase;

	memimageinit();
	base = used;	/* memopaque and its like stay */
	for(i = first; i < first+n; i++)
		onecase(i, verbose);
	if(first != 0 || n != Ncase)
		return 0;
	bad = 0;
	for(i = 0; i < nelem(fmts); i++)
		if(fmts[i].got != fmts[i].want){
			printf("test-draw: %s: 0x%08x, not 0x%08x\n", fmts[i].name, fmts[i].got, fmts[i].want);
			bad = 1;
		}
	if(bad)
		return 1;
	printf("test-draw: ok, %d drawings\n", n);
	return 0;
}
