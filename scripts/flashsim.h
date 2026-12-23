/*
 * The kernel and the flash for the power loss tests on the host
 * (test-datafs.c, test-ota.c), which include the source under test.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <setjmp.h>

/* ---- the kernel, as far as ramfs.c needs it (32-bit longs) */
#define ulong	unsigned int
#define uchar	unsigned char
typedef long long vlong;
typedef unsigned long long uvlong;
#define nil	((void*)0)
#define USED(...)
#define nelem(x)	(sizeof(x)/sizeof((x)[0]))
enum { KNAMELEN = 28, QTDIR = 0x80, QTFILE = 0, COPEN = 1, DEVDOTDOT = -1,
	OREAD = 0, OWRITE = 1, ORDWR = 2, OTRUNC = 16 };
#define DMDIR	0x80000000U
typedef struct QLock { int held; } QLock;
typedef struct { vlong path; ulong vers; uchar type; } Qid;
typedef struct { Qid qid; int type, mode, flag; vlong offset; void *aux; } Chan;
typedef struct { char *name; ulong mode; vlong length; Qid qid; } Dir;
typedef struct { char *name; Qid qid; vlong length; ulong perm; } Dirtab;
typedef struct { int x; } Walkqid, Block;
typedef struct {
	int dc; char *name;
	void (*reset)(void), (*init)(void), (*shutdown)(void);
	Chan *(*attach)(char*);
	Walkqid *(*walk)(Chan*, Chan*, char**, int);
	int (*stat)(Chan*, uchar*, int);
	Chan *(*open)(Chan*, int);
	void (*create)(Chan*, char*, int, ulong);
	void (*close)(Chan*);
	int (*read)(Chan*, void*, int, vlong);
	Block *(*bread)(Chan*, int, ulong);
	int (*write)(Chan*, void*, int, vlong);
	int (*bwrite)(Chan*, Block*, ulong);
	void (*remove)(Chan*);
	int (*wstat)(Chan*, uchar*, int);
} Dev;
static char Eexist[] = "exists", Enonexist[] = "nonexist", Eisdir[] = "isdir",
	Enotdir[] = "notdir", Eperm[] = "perm", Eshortstat[] = "stat", *eve = "eve";
static jmp_buf errlab[32];
static int nerrlab, nlocks;
static char *errmsg;
#define waserror()	setjmp(errlab[nerrlab++])
#define poperror()	(nerrlab--)
#define nexterror()	longjmp(errlab[--nerrlab], 1)
static void error(char *s) { errmsg = s; if(nerrlab == 0){ printf("error() with no waserror: %s\n", s); exit(1); } nexterror(); }
static void qlock(QLock *q) { if(q->held++){ printf("deadlock\n"); exit(1); } nlocks++; }
static void qunlock(QLock *q) { if(!q->held){ printf("unlock\n"); exit(1); } q->held = 0; nlocks--; }
static int verbose;
static int
print(char *fmt, ...)
{
	char f[512], *p;
	va_list a;

	if(!verbose)
		return 0;
	for(p = f; *fmt && p < f+500; fmt++){
		if(fmt[0] == 'l' && fmt[1] == 'u'){		/* %lud, %lux */
			*p++ = fmt[2] == 'd' ? 'u' : 'x';
			fmt += 2;
		}else if(fmt[0] == 'u' && fmt[1] == 'x' && p[-1] == 'x'){	/* 0x%ux */
			*p++ = 'x';
			fmt++;
		}else if(fmt[0] == 'u' && fmt[1] == 'x' && p[-1] == '%'){
			*p++ = 'x';
			fmt++;
		}else
			*p++ = *fmt;
	}
	*p = 0;
	va_start(a, fmt);
	vprintf(f, a);
	va_end(a);
	return 0;
}
#define snprint	snprintf
static void mkqid(Qid *q, vlong p, ulong v, int t) { q->path = p; q->vers = v; q->type = t; }
static void devdir(Chan *c, Qid q, char *n, vlong l, char *u, ulong p, Dir *d) { d->qid = q; d->name = n; d->length = l; d->mode = p; }
static Chan *devattach(int t, char *s) { return calloc(1, sizeof(Chan)); }
static int openmode(int m) { return m & 3; }
#define devopen(c, m, a, b, g)	((c)->mode = openmode(m), (c)->flag |= COPEN, (c)->offset = 0, (c))
#define devwalk(...)	nil
#define devstat(...)	0
#define devdirread(...)	0
#define convM2D(b, n, d, s)	(*(d) = *(Dir*)(b), 1)	/* the test passes a Dir */
#define devreset	nil
#define devinit		nil
#define devshutdown	nil
#define devbread	nil
#define devbwrite	nil

/*
 * ---- the flash.  It behaves as the chip: an erase sets 4 KB to 0xFF, a
 * program only clears bits, 64 bytes at a time.  It can lose power in any
 * of these commands, which then does nothing, all, or an arbitrary part of
 * its work, and longjmps to powerloss: the test boots what is left.
 */
enum { Sect = 4096, Big = 0x1f0000, Chunk = 64 };
static uchar flash[Big];
static long nops, cutat = -1;	/* commands so far; power goes in this one */
static int cutmode;		/* what the cut command still does */
static jmp_buf powerloss;
static int badbyte = -1;	/* this byte never programs right */
static unsigned rnd = 1;

static unsigned
rand31(void)
{
	rnd = rnd*1103515245 + 12345;
	return rnd>>8;
}

static void
command(uchar *p, uchar *want, int n)
{
	int i, odd;
	uchar m;

	if(cutat < 0 || nops++ != cutat){
		memmove(p, want, n);
		return;
	}
	odd = rand31()%n;
	for(i = 0; i < n; i++){
		m = 0;				/* 0: nothing */
		if(cutmode == 1)
			m = 0xff;		/* 1: all of it */
		if(cutmode == 2)
			m = rand31();		/* 2: any mixture of old and new bits */
		if(cutmode == 3)
			m = i < n/2 ? 0xff : 0;	/* 3: the first half */
		if(cutmode == 4)
			m = i == odd ? 0 : 0xff;	/* 4: all but one byte */
		p[i] = (p[i] & ~m) | (want[i] & m);
	}
	longjmp(powerloss, 1);
}

static void
inrange(ulong base, ulong len, ulong off, ulong n)
{
	if(off > len || n > len - off || base + len > sizeof flash){
		printf("access outside the partition: 0x%x+%u\n", off, n);
		exit(1);
	}
}

static int
flashrgnerase(ulong base, ulong len, ulong off, ulong n)
{
	uchar want[Sect];

	inrange(base, len, off, n);
	if((base+off)%Sect || n%Sect)
		return -1;
	off += base;
	memset(want, 0xff, Sect);
	for(; n > 0; off += Sect, n -= Sect)
		command(flash+off, want, Sect);
	return 0;
}

static int
flashrgnprog(ulong base, ulong len, ulong off, void *a, ulong n)
{
	uchar want[Chunk], *p;
	ulong m, i;

	inrange(base, len, off, n);
	off += base;
	for(p = a; n > 0; off += m, p += m, n -= m){
		m = Chunk - off%Chunk;
		if(m > n)
			m = n;
		for(i = 0; i < m; i++)
			want[i] = flash[off+i] & p[i];
		if(badbyte >= (int)off && badbyte < (int)(off+m))
			want[badbyte-off] = 0;
		command(flash+off, want, m);
	}
	return 0;
}

static int
flashrgnread(ulong base, ulong len, ulong off, void *a, ulong n)
{
	inrange(base, len, off, n);
	memmove(a, flash+base+off, n);
	return 0;
}
