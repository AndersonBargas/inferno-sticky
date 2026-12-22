/*
 * Host test of os/reterminal-sticky/sd.c: see test-bus.sh.
 *
 * A model of a card in SPI mode, clock by clock.  It can be pulled out,
 * put back, lose its power for a moment, be exchanged for another one, or
 * have a block that does not read.
 */
#include "test-bus.h"

typedef struct Chan { struct { uvlong path; ulong vers; int type; } qid; } Chan;
typedef struct Walkqid Walkqid;
typedef struct Dirtab { char name[16]; struct { uvlong path; ulong vers; int type; } qid; vlong length; int perm; } Dirtab;
typedef struct Dev { int dc; char *name; void *f[15]; } Dev;
#define QTDIR 0x80
static char Eio[] = "i/o error", Ebadarg[] = "bad arg", Ebadctl[] = "bad ctl", Eperm[] = "perm", Egreg[] = "greg";
#define devattach(a, b)	nil
#define devwalk(a, b, c, d, e, f, g)	nil
#define devstat(a, b, c, d, e, f)	0
#define devopen(c, m, t, n, g)	(c)
#define devdirread(a, b, c, d, e, f)	0
#define devgen	nil
static long
readstr(vlong off, void *a, long n, char *s)
{
	return snprint(a, n, "%s", s);
}
enum { devreset, devinit = 0, devshutdown = 0, devcreate = 0, devbread = 0, devbwrite = 0, devremove = 0, devwstat = 0 };
#define sddevtab	__attribute__((unused)) static sddevtab0
static int	buslocked;
static void spibuslock(void) { if(buslocked++) printf("FAIL bus locked twice\n"); }
static void spibusunlock(void) { buslocked--; }

#include "sd-host.c"

enum { Nblock = 2048 };

typedef struct Sd Sd;
struct Sd {
	uchar	id;
	uchar	data[Nblock][512];
};
static Sd	cards[2];
static Sd	*in;			/* the one in the slot */

/* the card's side */
static struct {
	int	sck, mosi, cs;
	int	nbit, ib, ob, miso;
	int	spi, ready, app, n41;
	uchar	cmd[6];
	int	ncmd;
	uchar	q[600];
	int	qh, qt;
	int	wlba, wn;		/* writing: bytes seen after the token */
	int	badlba, badtimes;
	int	ncmd0;
} s;
static uchar	wbuf[514];

static void
reset(void)
{
	s.spi = s.ready = s.app = s.n41 = 0;
	s.ncmd = s.qh = s.qt = 0;
	s.wlba = -1;
	s.nbit = 0;
	s.ob = 0xFF;
}

static void
put(int c)
{
	s.q[s.qt++] = c;
}

static void
putdata(uchar *p, int n)
{
	put(0xFF);
	put(0xFE);
	while(n-- > 0)
		put(*p++);
	put(0);
	put(0);
}

static void
docmd(void)
{
	int c, i, app;
	ulong arg;
	uchar r[16];

	c = s.cmd[0] & 0x3F;
	arg = s.cmd[1]<<24 | s.cmd[2]<<16 | s.cmd[3]<<8 | s.cmd[4];
	s.qh = s.qt = 0;
	app = s.app;
	s.app = 0;
	if(c == 0){
		s.ncmd0++;
		reset();
		s.spi = 1;
	}
	if(!s.spi)
		return;		/* still in SD mode: does not answer */
	put(0xFF);
	if(app && c == 41){
		if(++s.n41 >= 3)
			s.ready = 1;
		put(s.ready ? 0 : 1);
		return;
	}
	switch(c){
	case 0:
		put(1);
		return;
	case 8:
		put(1); put(0); put(0); put(1); put(0xAA);
		return;
	case 55:
		s.app = 1;
		put(!s.ready);
		return;
	case 58:
		put(!s.ready); put(0xC0); put(0xFF); put(0x80); put(0);
		return;
	}
	if(!s.ready){
		put(5);
		return;
	}
	switch(c){
	case 9:
		memset(r, 0, sizeof r);
		r[0] = 0x40;
		r[9] = Nblock/1024 - 1;
		put(0);
		putdata(r, 16);
		return;
	case 10:
		memset(r, in->id, sizeof r);
		put(0);
		putdata(r, 16);
		return;
	case 17:
		put(0);
		if(arg == s.badlba && s.badtimes != 0){
			s.badtimes--;
			put(0xFF);
			put(0x09);	/* error token */
			return;
		}
		putdata(in->data[arg], 512);
		return;
	case 24:
		put(0);
		s.wlba = arg;
		s.wn = -1;
		return;
	}
	put(5);
}

static int
nextout(void)
{
	return s.qh < s.qt ? s.q[s.qh++] : 0xFF;
}

static void
gotbyte(int b)
{
	if(s.wlba >= 0 && s.qh >= s.qt){
		if(s.wn < 0){
			if(b == 0xFE)
				s.wn = 0;
		}else{
			wbuf[s.wn++] = b;
			if(s.wn == 514){
				memmove(in->data[s.wlba], wbuf, 512);
				s.wlba = -1;
				s.qh = s.qt = 0;
				put(0x05);
				put(0); put(0); put(0);
			}
		}
	}else if(s.ncmd > 0 || (b & 0xC0) == 0x40){
		s.cmd[s.ncmd++] = b;
		if(s.ncmd == 6){
			s.ncmd = 0;
			docmd();
		}
	}
	s.ob = nextout();
}

void
gpiow(int reg, ulong v)
{
	int hi;

	now += 1;
	hi = reg == GOUT_W1TS;
	if(v == 1UL<<PMOSI)
		s.mosi = hi;
	else if(v == 1UL<<PCS){
		if(hi && !s.cs){
			s.nbit = s.ncmd = 0;
			s.ob = 0xFF;
		}
		s.cs = hi;
	}else if(v == 1UL<<PSCK){
		if(hi && !s.sck && !s.cs && in != nil){
			s.miso = s.ob>>(7-s.nbit) & 1;
			s.ib = s.ib<<1 | s.mosi;
			if(++s.nbit == 8){
				s.nbit = 0;
				gotbyte(s.ib & 0xFF);
			}
		}
		s.sck = hi;
	}
}

ulong
gpior(int reg)
{
	return (in == nil || s.cs || s.miso) << PMISO;
}

void i2cpinconf(int p, int ie, int pu) { }
void i2cpinset(int p, int v) { gpiow(v ? GOUT_W1TS : GOUT_W1TC, 1UL<<p); }
int i2cpinread(int p) { return 1; }
void sched(void) { }
void tsleep(Rendez *r, int (*f)(void*), void *a, int ms) { now += (uvlong)ms*1000; }

/* ---- the tests */
static int	nbad;
static uchar	buf[4096];

static void
insert(int i)
{
	in = &cards[i];
	reset();
}

static void
check(char *what, int ok, char *got)
{
	if(ok)
		return;
	nbad++;
	printf("test-sd: FAIL %s: %s\n", what, got ? got : "no error");
}

/* nil or the error */
static char*
opensd(Chan *c)
{
	memset(c, 0, sizeof *c);
	c->qid.path = Qdata;
	if(waserror())
		return errstr;
	sdopen(c, 0);
	poperror();
	return nil;
}

static char*
rw(Chan *c, int write, int n, vlong off)
{
	long r;

	if(waserror())
		return errstr;
	r = write ? sdwrite(c, buf, n, off) : sdread(c, buf, n, off);
	poperror();
	return r == n ? nil : "short";
}

static char*
rd(Chan *c, int id, int n, vlong off)
{
	char *e;
	int i;

	memset(buf, 0xEE, sizeof buf);
	if((e = rw(c, 0, n, off)) != nil)
		return e;
	for(i = 0; i < n; i++)
		if(buf[i] != (uchar)(id*7 + (off+i)/512))
			return "wrong data";
	return nil;
}

static char*
ctl(void)
{
	static char b[300];
	Chan c;

	memset(&c, 0, sizeof c);
	c.qid.path = Qctl;
	sdread(&c, b, sizeof b, 0);
	return b;
}

int
main(void)
{
	Chan c, d;
	char *e;
	int i, j, n;
	uvlong t;

	for(i = 0; i < 2; i++){
		cards[i].id = i+1;
		for(j = 0; j < Nblock; j++)
			memset(cards[i].data[j], (i+1)*7 + j, 512);
	}
	s.cs = 1;
	s.badlba = -1;

	e = opensd(&c);
	check("open without a card", e != nil, e);
	insert(0);
	e = opensd(&c);
	check("open", e == nil, e);
	e = rd(&c, 1, 3000, 700);
	check("read", e == nil, e);

	/* out and in again, or its power went for a moment */
	reset();
	e = rd(&c, 1, 3000, 700);
	check("read after the same card came back", e == nil, e);
	reset();
	memset(buf, 1*7 + 5, 512);
	e = rw(&c, 1, 512, 5*512);
	check("write after the same card came back", e == nil, e);
	e = rd(&c, 1, 1024, 5*512);
	check("what it wrote", e == nil, e);

	/* gone in the middle: one error per request, soon, and back later */
	in = nil;
	t = now;
	e = rd(&c, 1, 512, 0);
	check("read without the card", e != nil, e);
	e = rd(&c, 1, 512, 0);
	check("again", e != nil, e);
	check("a missing card is found out in 2 s", now - t < 2000000, "it took longer");
	insert(0);
	e = rd(&c, 1, 512, 0);
	check("read with the card back", e == nil, e);

	/* a block that fails once, and one that always does */
	s.badlba = 9;
	s.badtimes = 1;
	e = rd(&c, 1, 1024, 9*512);
	check("a block that fails once", e == nil, e);
	s.badtimes = -1;
	n = s.ncmd0;
	e = rd(&c, 1, 1024, 9*512);
	check("a bad block", e != nil, e);
	check("one init per request", s.ncmd0 - n <= 1, "more");
	e = rd(&c, 1, 1024, 20*512);
	check("the blocks after a bad one", e == nil, e);
	s.badtimes = 0;

	/* another card: nothing of the old one may be written on it */
	insert(1);
	memset(buf, 0x55, 512);
	e = rw(&c, 1, 512, 3*512);
	check("write to a card that was changed", e != nil, e);
	check("the new card is intact", cards[1].data[3][0] == (uchar)(2*7+3), "written");
	e = rw(&c, 1, 512, 3*512);
	check("again", e != nil && cards[1].data[3][0] == (uchar)(2*7+3), e);
	e = opensd(&d);
	check("open of the new card", e == nil, e);
	e = rd(&d, 2, 2048, 100);
	check("read of the new card", e == nil, e);
	e = rd(&c, 1, 512, 0);
	check("the old file still fails", e != nil, e);
	if(getenv("V"))
		printf("%s", ctl());
	check("locks", buslocked == 0 && card.held == 0 && nerrs == 0, "left behind");
	if(nbad == 0)
		printf("test-sd: ok\n");
	return nbad != 0;
}
