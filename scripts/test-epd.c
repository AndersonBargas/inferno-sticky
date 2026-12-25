/*
 * Host test of os/reterminal-sticky/epd.c: see test-epd.sh.
 *
 * The driver is compiled here whole.  Every register it touches goes
 * through hostreg(), behind which there is a model of the panel (the
 * decoding of qemu/patches/0001, on SPI2 and on the bit-bang) and a clock
 * that only advances when the driver waits, so minutes of idle screen take
 * no time.  The model can lose a transfer, never raise BUSY or never lower
 * it, at a chosen moment; what the test looks at is the glass, and the two
 * planes the driver sent for it, bit by bit against refplanes().
 */
#define _DEFAULT_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/mman.h>

/* ---- what the driver takes from the kernel */
#define ulong	unsigned int		/* 32 bits, as on the board */
typedef unsigned char uchar;
typedef struct Rendez { int x; } Rendez;
typedef struct QLock { int held; } QLock;
typedef struct Proc { Rendez sleep; } Proc;
#define nil	((void*)0)
#define USED(x)	((void)(x))
#define nelem(x)	((int)(sizeof(x)/sizeof((x)[0])))

void	*malloc(unsigned long);
void	*memset(void*, int, unsigned long);
void	*memmove(void*, const void*, unsigned long);
int	memcmp(const void*, const void*, unsigned long);
int	strcmp(const char*, const char*);
int	atoi(const char*);
char	*getenv(const char*);
int	printf(const char*, ...);

#include "board.h"

static Proc	proc, *up = &proc;
static int	scrscale = 2;
int	bqpct = 80;

static volatile ulong *hostreg(uintptr_t);
static void	print(char*, ...);
static void	delay(int);
static void	sched(void);
static int	return0(void *a) { return 0; }
static void	sleep(Rendez*, int(*)(void*), void*);
static void	tsleep(Rendez*, int(*)(void*), void*, int);
static void	wakeup(Rendez *r) { }
static void	qlock(QLock*);
static void	qunlock(QLock*);
static uchar	*screenfb(int*, int*);
#define waserror()	0
#define poperror()
#define nexterror()
#define perfmark(s)
#define perfdump()
#define klogconsole(n)
#define beatrefresh()
#define faultstep(step)
int	epdbusy(void);
void	epdmarkdirty(int, int, int, int);
char	*epdwatch(void);

/* /dev/faultctl (os/esp32s3/devfault.c): the `at'th operation fails, `n' times */
enum { FaultUpdate, FaultWait, FaultSpi, NFaultclass };
static struct { int class, at, n, hits; } fpoint = { -1 };
static int
faultop(int class, ulong addr)
{
	if(class != fpoint.class || --fpoint.at > 0 || fpoint.n <= 0)
		return 0;
	fpoint.n--;
	fpoint.hits++;
	return 1;
}

static void *hmalloc(int);
#define malloc	hmalloc
#include "epd-host.c"
#undef malloc

/* ---- the clock and the drawing process */
typedef unsigned long long uvlong;
enum { Sec = 1000000, Ms = 1000 };

static uvlong	now = 5*Sec;		/* us */
static uvlong	stopat;
static jmp_buf	stopjmp;
static uvlong	lastwatch;
static uchar	fb[PANELW*PANELH];
static int	W, H;
static int	nbad, verbose;
static char	*test = "?";
static int	nstuck;		/* the watch said that the kproc is stuck */

/* one client: `left' drawings, `every' us apart, from `next' on */
static struct { uvlong next; int every, left; void (*draw)(void); } client;

static void
bad(char *what, int a, int b)
{
	if(nbad++ < 40)
		printf("test-epd: FAIL %s: %s (%d, %d)\n", test, what, a, b);
}

static void
clientrun(void)
{
	while(client.left > 0 && client.next <= now){
		client.left--;
		client.next += client.every;
		client.draw();
	}
	if(now - lastwatch >= 100*Ms){	/* the "beat" kproc */
		lastwatch = now;
		epdwatch();
	}
}

static void
pass(uvlong until, int (*cond)(void*), void *a)
{
	uvlong t;

	while(now < until && !cond(a)){
		t = until;
		if(client.left > 0 && client.next < t)
			t = client.next > now ? client.next : now;
		if(t > now + 100*Ms)
			t = now + 100*Ms;
		now = t;
		clientrun();
	}
}

static int	waiting;
static void	run(uvlong);

static void
tsleep(Rendez *r, int (*cond)(void*), void *a, int ms)
{
	uvlong t;

	if(waiting){		/* epdwaitshown, of another process: the kproc runs */
		waiting = 0;
		run(3*Sec);	/* a shorter one would begin the wait for epdidle() again */
		waiting = 1;
		return;
	}
	t = now + (uvlong)ms*Ms;
	if(cond == epdcond){
		if(t > stopat)
			t = stopat;
		pass(t, cond, a);
		if(now >= stopat && !cond(a))
			longjmp(stopjmp, 1);
		return;
	}
	pass(t, cond, a);
}

static void
sleep(Rendez *r, int (*cond)(void*), void *a)
{
	tsleep(r, cond, a, 1<<21);
}

#define	Partial	0xcc		/* how a partial starts */
static int	nodith;			/* no memory for dithfb, once */
static int	maxmem = -1;		/* no memory after this many buffers */
static int	nmem, memsize;
static void*
hmalloc(int n)
{
	static int k;

	if(++k == 3 && nodith || nmem == maxmem)
		return nil;
	nmem++;
	memsize += n;
	return malloc(n);
}

static void delay(int ms) { now += (uvlong)ms*Ms; }
static void sched(void) { clientrun(); }

static void
qlock(QLock *q)
{
	if(q->held++)
		bad("qlock held", q->held, 0);
}

static void
qunlock(QLock *q)
{
	if(--q->held)
		bad("qunlock", q->held, 0);
}

static uchar	refnew[PANELW*PANELH];	/* the frame of this refresh */

static uchar*
screenfb(int *w, int *h)
{
	memmove(refnew, fb, sizeof fb);	/* a refresh starts here */
	*w = W;
	*h = H;
	return fb;
}

static void
print(char *f, ...)
{
	va_list a;
	char o[1200], num[16], *p, *s;
	unsigned v, base;
	int n, i;

	if(strstr(f, "waking the kproc") != nil)
		nstuck++;
	if(!verbose)
		return;
	va_start(a, f);
	p = o;
	for(; *f && p < o + sizeof o - 200; f++){
		if(*f != '%'){
			*p++ = *f;
			continue;
		}
		base = 0;
		for(f++; *f >= '0' && *f <= '9' || *f == '.' || *f == 'l' || *f == 'u'; f++)
			if(*f == 'u')
				base = 10;
		if(*f == '%'){
			*p++ = '%';
			continue;
		}
		if(*f == 's'){
			for(s = va_arg(a, char*); *s && p < o + sizeof o - 200; )
				*p++ = *s++;
			continue;
		}
		v = va_arg(a, unsigned);
		if(*f == 'x')
			base = 16;
		else if(base == 0){
			base = 10;
			if((int)v < 0){
				*p++ = '-';
				v = -v;
			}
		}
		for(n = 0; n == 0 || v; v /= base)
			num[n++] = "0123456789abcdef"[v%base];
		while(n > 0)
			*p++ = num[--n];
	}
	*p = 0;
	va_end(a);
	i = now/1000;
	printf("[%d.%03d] %s", i/1000, i%1000, o);
}

/* ---- the panel */
enum { Any = -1 };			/* any waveform */
enum { None, Norise, Stuck, Lose };	/* faults; Lose: SPI2 hangs, bits get lost */

static struct {
	uchar	ram[2][PLANESZ];
	uchar	glass[PANELW*PANELH];	/* 0..3 */
	int	plane, xa, ya, col, row, y0, y1;
	int	cmd, argn;
	uchar	arg[8];
	int	upd, hv, arg21;
	int	image;			/* a waveform is running: its 0x22 */
	uvlong	busyend;
	ulong	pins;
	int	bit, nbit;
	int	hung;			/* SPI2: USR does not clear */

	int	nreset;			/* hardware resets */
	uchar	lut[105];		/* 0x32 */
	int	nlut, lutok;
	int	pulses;			/* of our waveform, since the planes were written */
	int	nact, nfull, nmono, npart, noff;	/* waveforms asked; nmono: the 0xF7 of nfull */
	int	painted;		/* images that reached the glass */

	/* the fault: from waveform `at' on (or, Lose, byte `at'), `times' times */
	int	fault, what, at, times;
	int	nbytes;
} pan;
/* the oldest drawing the current image shows, and the one the next will */
static uvlong	first, nextfirst, worst;

static ulong	seed = 1;
static int
rnd(int n)
{
	seed = seed*1103515245 + 12345;
	return (seed>>8) % n;
}

static void
garbage(void)
{
	int i;

	for(i = 0; i < 20000; i++)
		pan.glass[rnd(PANELW*PANELH)] = rnd(4);
}

/*
 * What the driver has to know, a byte a pixel and one pixel at a time: the
 * level on the glass, whether it is there as the dither pattern, and the
 * partials that drove the pixel since the last full.
 */
static uchar	refold[PANELW*PANELH], refdith[PANELW*PANELH], refwear[PANELW*PANELH];

/* the panel pixel (x, y) of level `l' as a partial draws it: 1 = white */
static int
refbit(int l, int x, int y)
{
	switch(l){
	case 0:
		return 0;
	case 1:
		return (x + y) & 1;
	case 2:
		return ((x | y) & 1) != 0;
	}
	return 1;
}

/* the bits a waveform has to find in the planes, for every panel pixel */
static void
refplanes(void)
{
	int x, y, i, l, pl, t, n, o, a, b, r, nerr, nwear;

	if(wiping)
		return;
	nerr = 0;
	for(y = 0; y < PANELH; y++){
		r = (PANELH-1-y)*ROWBYTES;
		for(x = 0; x < PANELW; x++){
			i = y/scrscale*W + x/scrscale;
			l = refnew[i]>>6;
			pl = refold[i];
			t = refbit(l, x, y);
			if(pan.upd == 0xf7)
				n = o = t;
			else if(pan.upd == 0xd7){
				n = l < 2;
				o = (l & 1) == 0;
			}else if(l == pl && !refdith[i] && (l == 1 || l == 2))
				n = o = 0;	/* a true grey stays */
			else{
				n = t;
				if(!refdith[i] && (pl == 1 || pl == 2))
					o = !t;
				else
					o = refbit(pl, x, y);
			}
			a = pan.ram[0][r + x/8]>>(7 - x%8) & 1;
			b = pan.ram[1][r + x/8]>>(7 - x%8) & 1;
			if(a != n || b != o)
				nerr++;
		}
	}
	if(nerr)
		bad("wrong bits in the planes", nerr, pan.nact);

	if(pan.upd != Partial || wearfb == nil)
		return;
	nwear = 0;
	for(i = 0; i < W*H; i++){
		if(refnew[i]>>6 != refold[i] && refwear[i] < 255)
			refwear[i]++;
		if(wearfb[i] != refwear[i])
			nwear++;
	}
	if(nwear)
		bad("wrong wear", nwear, pan.nact);
}

/* the waveform ended: its frame is on the glass */
static void
refshown(void)
{
	int i, l;

	if(wiping)
		return;
	for(i = 0; i < W*H; i++){
		l = refnew[i]>>6;
		if(pan.image == 0xd7)
			refdith[i] = refwear[i] = 0;
		else if(pan.image == 0xf7){
			refdith[i] = l == 1 || l == 2;
			refwear[i] = 0;
		}else if(l != refold[i])
			refdith[i] = l == 1 || l == 2;
		refold[i] = l;
	}
}

static void
paint(void)
{
	int x, y, a, b, r, l;

	for(y = 0; y < PANELH; y++){
		r = (PANELH-1-y)*ROWBYTES;
		for(x = 0; x < PANELW; x++){
			a = pan.ram[0][r + x/8]>>(7 - x%8) & 1;
			b = pan.ram[1][r + x/8]>>(7 - x%8) & 1;
			if(pan.image == 0xf7){
				if(pan.arg21 != 0)
					bad("mono full: 0x21", pan.arg21, 0);
				pan.glass[y*PANELW + x] = a ? 3 : 0;
			}else if(pan.image == 0xd7){
				l = !a<<1 | !b;
				pan.glass[y*PANELW + x] = l;
			}else if(a != b)
				pan.glass[y*PANELW + x] = a ? 3 : 0;
		}
	}
	refshown();
	pan.painted++;
	if(first && now - first > worst)
		worst = now - first;
	first = nextfirst;
	nextfirst = 0;
}

static int
panbusy(void)
{
	if(pan.busyend && now >= pan.busyend){
		if(pan.image)
			paint();
		pan.image = 0;
		pan.busyend = 0;
	}
	return pan.busyend != 0;
}

/* `kind' of moment: does the fault hit here? */
static int
fault(int what)
{
	if(pan.fault == None || pan.times == 0 ||
	    pan.what != what && (pan.what != Any || what == 0))
		return 0;
	if(--pan.at >= 0)
		return 0;
	pan.at = 0;
	pan.times--;
	return 1;
}

static void
activate(void)
{
	int f;

	if(panbusy())
		bad("two waveforms at once", pan.upd, pan.image);
	pan.nact++;
	f = None;
	if(fault(pan.upd))
		f = pan.fault;
	if(f == Norise)
		return;
	if(pan.upd == 0x03 && pan.pulses > 0 && pan.pulses < 5)
		bad("powered off in the middle of the pulses", pan.pulses, 5);
	if(pan.upd & 0x10)
		pan.lutok = 0;		/* the panel's own waveform again */
	if(pan.upd == 0x80)
		pan.busyend = now + 1*Ms;
	else if(pan.upd == 0xcc || pan.upd == 0x0c){
		if(!pan.lutok || pan.lut[10] != 0x80 || pan.lut[20] != 0x40 ||
		    pan.lut[0] != 0 || pan.lut[30] != 0)
			bad("pulse without our waveform", pan.lutok, pan.nlut);
		if(pan.upd == 0x0c && !pan.hv)
			bad("pulse without the high voltage", 0, 0);
		if(pan.pulses == 0){
			refplanes();
			pan.npart++;
		}
		pan.pulses++;
		pan.hv = 1;
		pan.image = pan.pulses == 5 ? Partial : 0;
		if(pan.pulses > 5)
			bad("too many pulses", pan.pulses, 5);
		pan.busyend = now + 89*Ms;
	}else if(pan.upd == 0x03){
		pan.noff++;
		pan.hv = 0;
		pan.busyend = now + 50*Ms;
	}else{
		refplanes();
		pan.image = pan.upd;
		if(pan.upd != 0xf7 && pan.upd != 0xd7)
			bad("not a waveform of this driver", pan.upd, pan.nact);
		pan.hv = 0;
		pan.nfull++;
		if(pan.upd == 0xf7)
			pan.nmono++;
		pan.busyend = now + (pan.upd == 0xf7 ? 1700 : 1200)*Ms;
	}
	if(f == Stuck){
		if(pan.image)
			garbage();
		pan.image = 0;
		pan.busyend = ~0ULL;
	}
}

static void
panbyte(int b, int dc)
{
	if(!dc){
		pan.cmd = b;
		pan.argn = 0;
		pan.nlut = b == 0x32 ? 0 : pan.nlut;
		if(b == 0x24 || b == 0x26){
			if(pan.pulses > 0 && pan.pulses < 5 && pan.hv)
				bad("planes written between pulses", pan.pulses, 0);
			pan.pulses = 0;
			pan.plane = b == 0x26;
			pan.col = pan.xa;
			pan.row = pan.ya;
		}else if(b == 0x20)
			activate();
		return;
	}
	if(pan.cmd == 0x24 || pan.cmd == 0x26){
		if(pan.row >= 0 && pan.row < PANELH)
			pan.ram[pan.plane][pan.row*ROWBYTES + pan.col] = b;
		if(++pan.col == ROWBYTES){
			pan.col = pan.xa;
			pan.row--;
		}
		return;
	}
	if(pan.cmd == 0x32 && pan.nlut < sizeof pan.lut){
		pan.lut[pan.nlut++] = b;
		pan.lutok = pan.nlut == sizeof pan.lut;
	}
	if(pan.argn < 8)
		pan.arg[pan.argn++] = b;
	switch(pan.cmd){
	case 0x4e:
		if(pan.argn == 2)
			pan.xa = pan.arg[0] | pan.arg[1]<<8;
		break;
	case 0x4f:
		if(pan.argn == 2)
			pan.ya = pan.arg[0] | pan.arg[1]<<8;
		break;
	case 0x21:
		pan.arg21 = b;
		break;
	case 0x22:
		pan.upd = b;
		break;
	case 0x46:
	case 0x47:
		memset(pan.ram[pan.cmd - 0x46], b, PLANESZ);
		pan.busyend = now + 16*Ms;
		break;
	}
}

static void
panreset(void)
{
	int i;

	pan.nreset++;
	/* what a hardware reset leaves in the RAM is not known */
	for(i = 0; i < PLANESZ; i++)
		pan.ram[0][i] = i*7, pan.ram[1][i] = i*13;
	pan.busyend = 0;
	pan.image = 0;
	pan.hung = 0;
	pan.hv = 0;
	pan.lutok = 0;
	pan.pulses = 0;
}

static void
pinsset(ulong p)
{
	ulong was;

	was = pan.pins;
	pan.pins = p;
	if((was & RSTMASK) && !(p & RSTMASK))
		panreset();
	if(!(p & CSMASK) && (was & CSMASK))
		pan.nbit = 0;
	if(!(p & CSMASK) && (p & SCKMASK) && !(was & SCKMASK)){
		pan.bit = pan.bit<<1 | (p & MOSIMASK) != 0;
		if(++pan.nbit == 8){
			pan.nbit = 0;
			panbyte(pan.bit & 0xff, (p & DCMASK) != 0);
		}
	}
}

/* ---- the registers: a write is carried out at the next access */
#define R(a)	(*(volatile ulong*)(uintptr_t)(a))

static volatile ulong*
hostreg(uintptr_t a)
{
	static uintptr_t last;
	ulong v;
	int i, n;

	switch(last){
	case GPIOBASE+GOUT_W1TS:
		pinsset(pan.pins | R(last));
		break;
	case GPIOBASE+GOUT_W1TC:
		pinsset(pan.pins & ~R(last));
		break;
	case SYSTIMER+STUNIT0_OP:
		if(R(last) & STUPDATE){
			now++;
			R(SYSTIMER+STUNIT0_VALUE_LO) = now*STTICKUS;
			R(SYSTIMER+STUNIT0_VALUE_HI) = now*STTICKUS>>32;
			R(last) = STVALID;
		}
		break;
	case SPIBASE+SPICMD:
		v = R(last);
		if(v & SPIUSR && !pan.hung){
			n = (R(SPIBASE+SPIMSDLEN) + 1)/8;
			now += n;		/* 10 MHz */
			if(!(pan.pins & CSMASK))
				for(i = 0; i < n; i++)
					panbyte(R(SPIBASE+SPIW0+(i&~3))>>8*(i&3) & 0xff,
						(pan.pins & DCMASK) != 0);
			if(!(pan.pins & CSMASK) && fault(0))
				pan.hung = 1;
		}
		R(last) = pan.hung ? v & SPIUSR : 0;
		break;
	}
	last = a;
	if(a == GPIOBASE+GIN){
		now++;
		R(a) = panbusy() ? 1UL<<PBUSY : 0;
	}
	return &R(a);
}

/* ---- the checks */

/* run the panel's process for `us' and stop when it sleeps */
static void
run(uvlong us)
{
	stopat = now + us;
	if(setjmp(stopjmp) == 0)
		epdkproc(nil);
	hostreg(0);
	panbusy();
}

/* the glass has to be the framebuffer; grey true or dithered */
static int
wrong(void)
{
	int x, y, l, g, n;

	n = 0;
	for(y = 0; y < PANELH; y++)
		for(x = 0; x < PANELW; x++){
			l = fb[y*H/PANELH*W + x*W/PANELW]>>6;
			g = pan.glass[y*PANELW + x];
			if(g != l && (l == 0 || l == 3 || g != (refbit(l, x, y) ? 3 : 0)))
				n++;
		}
	return n;
}

static void
checkglass(char *what)
{
	int n;

	n = wrong();
	if(n)
		bad(what, n, pan.nact);
}

static void
block(int x, int y, int w, int h, int v)
{
	int i;

	for(i = y; i < y + h; i++)
		memset(fb + i*W + x, v, w);
	epdmarkdirty(x, y, x + w, y + h);
}

/* a rectangle of noise in the given levels */
static void
noise(int grey)
{
	int x, y, w, h, i, j, v;

	w = 20 + rnd(W/3);
	h = 10 + rnd(H/3);
	x = rnd(W - w);
	y = rnd(H - h);
	for(i = y; i < y + h; i++)
		for(j = x; j < x + w; j++){
			v = grey ? rnd(4) : rnd(2)*3;
			fb[i*W + j] = v<<6 | rnd(64);
		}
	epdmarkdirty(x, y, x + w, y + h);
}

static int	nticks;
static void
tick(void)
{
	nticks++;
	if(epdinrefresh && epdphase < PH_OFF){	/* after its snapshot */
		if(!nextfirst)
			nextfirst = now;
	}else if(!first)
		first = now;
	block(8*(nticks%20), 8, 8, 8, nticks/20%2 ? 0xff : 0);
}

/* the wear of `n' real partials, so that the clean becomes due */
static void
wearout(int n)
{
	int i;

	for(i = 0; i < n && !cleandue; i++){
		block(40, 40, 40, 20, i&1 ? 0xff : 0);
		run(700*Ms);
	}
	if(!cleandue)
		bad("the clean did not become due", n, 0);
}

/* the image is on the glass and nothing is owed */
static void
settle(void)
{
	pan.fault = None;
	bqpct = 80;
	epdok = 1;
	run(130*(uvlong)Sec);
	checkglass("settled");
	if(cleandue)
		bad("a clean is still due", 0, 0);
	if(pan.hv)
		bad("high voltage left on", 0, 0);
}

/* no grey in the frame or on the glass: fulls are 0xF7 and partials can run */
static void
plain(void)
{
	block(0, 0, W, H, 0xff);
	settle();
}

static void
setfault(int what, int kind, int at, int times)
{
	pan.what = what;
	pan.fault = kind;
	pan.at = at;
	pan.times = times;
}

/* every mix of the row builders, glass checked after each image */
static void
testimages(void)
{
	int i, wait;

	test = "images";
	wait = maxmem >= 0 ? 4*Sec : 0;	/* time for a full each time */
	for(i = 0; i < 60 && !nodith; i++){
		epddither = i/15 != 1;
		noise(i%3 == 0);
		run(wait ? wait : 1200*Ms);
		checkglass("image");
	}
	epddither = 1;
	/* dithering off, black and white only */
	settle();
	epddither = 0;
	for(i = 0; i < 12; i++){
		noise(0);
		run(wait ? wait : 600*Ms);
		checkglass("mono image");
	}
	epddither = 1;
	settle();
}

/*
 * With memory for only the first `maxmem' buffers the screen still has to
 * be right, with more fulls; and then the rest of them appear.
 */
static void
testmem(void)
{
	int n;

	testimages();
	if(nmem != maxmem)
		bad("buffers", nmem, maxmem);
	test = "same frame, little memory";
	n = pan.nact;
	epdmarkdirty(0, 0, W, H);
	run(5*Sec);
	if(pan.nact != n)
		bad("sent again", pan.nact - n, 0);
	maxmem = -1;
	testimages();
	if(nmem != 4)
		bad("buffers once there is memory", nmem, 4);
}

/*
 * One failure at each step, during a partial and during a full: with no
 * further drawing the glass has to end up right, and the same frame drawn
 * again must not be skipped as already shown.
 */
static void
testfaults(void)
{
	static struct { char *name; int what, kind, at, full; } f[] = {
		{"partial: BUSY does not rise", Partial, Norise, 0, 0},
		{"partial: waveform never ends", Partial, Stuck, 0, 0},
		{"partial: power-off never ends", 0x03, Stuck, 0, 0},
		{"full: BUSY does not rise", 0xf7, Norise, 0, 1},
		{"full: waveform never ends", 0xf7, Stuck, 0, 1},
		{"SPI2 hangs in the first command", 0, Lose, 0, 0},
		{"SPI2 hangs in plane 0x24", 0, Lose, 400, 0},
		{"SPI2 hangs in plane 0x26", 0, Lose, 1400, 0},
	};
	int i, hw, times, spi;

	spi = spihw;
	for(i = 0; i < nelem(f); i++)
		for(hw = 0; hw <= spi; hw++)
			for(times = 1; times <= 2; times++){
				if(f[i].what == 0 && (!hw || times > 1))
					continue;	/* only SPI2 hangs */
				test = f[i].name;
				spihw = hw;
				spipins(hw);
				plain();
				if(f[i].full)
					epdcleansoon(1);
				noise(0);
				if(times == 1)
					setfault(f[i].what, f[i].kind, f[i].at, 1);
				else	/* and the retry, which is a full */
					setfault(Any, f[i].kind, f[i].what == 0x03, 2);
				run(30*Sec);
				if(pan.times)
					bad("the fault did not happen", i, times);
				if(!epdok)
					bad("panel given up", hw, times);
				checkglass("no recovery");
				epdmarkdirty(0, 0, W, H);
				run(5*Sec);
				checkglass("no recovery, frame drawn again");
			}
	spihw = spi;
	spipins(spi);
	settle();

	/* failures far apart are not a dead panel */
	test = "failures far apart";
	plain();
	for(i = 0; i < 4; i++){
		setfault(Partial, Stuck, 0, 1);
		noise(0);
		run(20*Sec);
		setfault(0xf7, Stuck, 0, 2);
		epdcleansoon(1);
		noise(0);
		run(20*Sec);
		if(!epdok)
			bad("panel given up", i, 0);
		checkglass("no recovery");
	}
	settle();
}

/* a clean is owed until a full waveform ran */
static void
testclean(void)
{
	int n, idle;

	test = "clean";
	settle();
	wearout(20);
	idle = epdidlecleans;
	n = pan.nfull;
	run((epdcleanms - 1000)*Ms);	/* a pause in the typing */
	if(pan.nfull != n)
		bad("flashed in a short pause", pan.nfull - n, 0);
	run(6*Sec);			/* run() starts the current wait over */
	if(pan.nfull != n + 1 || epdidlecleans != idle + 1 || cleandue)
		bad("one idle clean expected", pan.nfull - n, epdidlecleans - idle);
	checkglass("after the clean");

	/* a page change takes the clean with it: one image, no flash later */
	test = "clean with a page change";
	wearout(20);
	n = pan.nfull;
	idle = pan.painted;
	block(0, 0, W, H/4, fb[0] ? 0 : 0xff);
	run(30*Sec);
	if(pan.nfull != n + 1 || pan.painted != idle + 1 || cleandue)
		bad("one full expected", pan.nfull - n, pan.painted - idle);
	checkglass("after the page change");

	/* typing without a pause: the clean comes after EPDPARTCAP partials */
	test = "clean without a pause";
	settle();
	n = pan.nfull;
	for(idle = 0; idle < 60 && pan.nfull == n; idle++){
		block(40, 40, 40, 20, idle&1 ? 0xff : 0);
		run(1500*Ms);
	}
	if(idle < EPDPARTMAX + EPDPARTCAP || idle > EPDPARTMAX + EPDPARTCAP + 1)
		bad("partials before the clean", idle, EPDPARTMAX + EPDPARTCAP);

	/* the clock alone: small partials earn a clean too, more slowly */
	test = "clean after small partials";
	settle();
	block(40, 40, 40, 20, 0xff);
	epdcleansoon(0);		/* count from zero */
	settle();
	n = pan.nfull;
	for(idle = 0; idle < 60 && pan.nfull == n; idle++){
		block(40, 40, 6, 6, idle&1 ? 0xff : 0);
		run(60*(uvlong)Sec);
	}
	if(idle != EPDPARTALL)
		bad("small partials before the clean", idle, EPDPARTALL);
	checkglass("after the clean");
	epdsetcleanevery(0);
	n = pan.nfull;
	for(idle = 0; idle < 2*EPDPARTALL; idle++){
		block(40, 40, 6, 6, idle&1 ? 0xff : 0);
		run(60*(uvlong)Sec);
	}
	if(pan.nfull != n)
		bad("cleaned with the count off", pan.nfull - n, 0);
	epdsetcleanevery(EPDPARTALL);

	test = "clean on a low battery";
	wearout(20);
	bqpct = 5;
	idle = epdidlecleans;
	n = pan.painted;
	run(600*(uvlong)Sec);
	if(pan.painted != n)
		bad("refreshes of an idle screen", pan.painted - n, 0);
	if(!cleandue || epdidlecleans != idle)
		bad("the clean was forgotten", cleandue, epdidlecleans - idle);
	bqpct = 50;
	n = pan.nfull;
	run(120*(uvlong)Sec);
	if(pan.nfull != n + 1 || epdidlecleans != idle + 1 || cleandue)
		bad("no clean once charged", pan.nfull - n, epdidlecleans - idle);

	test = "clean that fails";
	wearout(20);
	idle = epdidlecleans;
	setfault(0xf7, Stuck, 0, 2);	/* both tries */
	run((epdcleanms + 100)*Ms);	/* the first, and nothing after it */
	if(!cleandue || epdidlecleans != idle)
		bad("a failed clean was counted", cleandue, epdidlecleans - idle);
	run(30*Sec);
	if(cleandue || epdidlecleans != idle + 1)
		bad("no clean after the failure", cleandue, epdidlecleans - idle);
	checkglass("after the failure");

	/* the sleep screen's: asked once, done once, the clear before the greys included */
	test = "epdctl clean that fails";
	settle();
	n = pan.nmono;
	setfault(0xd7, Stuck, 0, 2);
	epdcleansoon(1);
	noise(1);
	run(30*Sec);
	if(pan.nmono == n || epdcleannext)
		bad("the clean was lost", pan.nmono - n, epdcleannext);
	checkglass("after the failure");
	settle();
}

/* the black and white full, the fade test, the wipe and the pulses */
static void
testmonofull(void)
{
	int i, n, p;

	settle();
	test = "mono full";
	epdcleansoon(1);
	noise(1);
	run(20*Sec);
	checkglass("after the full");
	noise(1);
	run(3*Sec);
	checkglass("partial after the full");
	n = pan.nfull;
	p = pan.npart;
	epdfadetest(20);
	run(60*Sec);
	if(pan.nfull != n + 1 || pan.npart != p + 20)
		bad("fadetest: 1 full and 20 partials", pan.nfull - n, pan.npart - p);
	checkglass("after the fade test");
	/* the sleep screen: cleared, then true greys; no partial over those */
	test = "sleep screen";
	settle();
	n = pan.nmono;
	p = pan.npart;
	epdcleansoon(1);
	noise(1);
	run(5*Sec);
	if(pan.nmono != n + 1 || pan.npart != p || !glassgrey)
		bad("a clear and a grey image", pan.nmono - n, pan.npart - p);
	noise(0);
	run(5*Sec);
	if(pan.nmono != n + 2 || pan.npart != p || glassgrey)
		bad("a black and white full after it", pan.nmono - n, pan.npart - p);
	checkglass("after the sleep screen");
	noise(0);
	run(5*Sec);
	if(pan.npart != p + 1)
		bad("then partials", pan.npart - p, 1);
	checkglass("the partial after it");

	/* a clean asked by hand: black and white, and partials go on after it */
	test = "epdctl clean";
	settle();
	n = pan.nfull;
	p = pan.npart;
	epdcleansoon(0);
	noise(1);
	run(5*Sec);
	if(pan.nfull != n + 1 || pan.upd != 0xf7 || glassgrey)
		bad("one black and white full", pan.nfull - n, pan.upd);
	noise(1);
	run(5*Sec);
	if(pan.nfull != n + 1 || pan.npart != p + 1)
		bad("then a partial", pan.nfull - n, pan.npart - p);
	checkglass("the partial after it");
	n = pan.nfull;
	p = pan.npart;
	epdfadetest(0);
	run(10*Sec);
	if(pan.nfull != n + 1 || pan.npart != p)
		bad("fadetest 0: the clean alone", pan.nfull - n, pan.npart - p);

	/* the glass both ways, with a client drawing meanwhile */
	test = "wipe";
	settle();
	n = pan.nmono;
	p = pan.npart;
	epdwipe(3);
	noise(1);
	run(60*Sec);
	if(pan.nmono != n + 7 || pan.npart != p || panelunk)
		bad("3 blacks, 3 whites and the screen", pan.nmono - n, pan.npart - p);
	checkglass("after the wipe");
	n = pan.nmono;
	setfault(0xf7, Stuck, 1, 1);
	epdwipe(3);
	run(60*Sec);
	if(pan.times || panelunk || !epdok)
		bad("a wipe that fails", panelunk, pan.nmono - n);
	checkglass("after the failure");

	/* partials in a row: one reset, and the power off after each */
	test = "pulse";
	settle();
	n = pan.nreset;
	p = pan.noff;
	epdfadetest(20);
	run(1*Sec);			/* the kproc goes through it in one go */
	if(fadeleft || pan.nreset != n + 2 || pan.noff != p + 20)
		bad("resets and power-offs", pan.nreset - n, pan.noff - p);
	checkglass("after the fade test");
	epdsleeplock();
	if(pan.hv)
		bad("sleeping with the power on", 0, 0);
	epdsleepunlock();
	n = pan.nreset;
	noise(1);
	run(5*Sec);
	if(pan.nreset != n + 1)
		bad("a reset after the sleep", pan.nreset - n, 1);
	checkglass("after the sleep");
	for(i = 0; i < 3; i++){
		plain();
		setfault(i < 2 ? 0xcc : 0x0c, i ? Stuck : Norise, i == 2 ? 2 : 0, 1);
		noise(0);
		run(20*Sec);
		if(pan.times || panelunk || pan.hv)
			bad("a pulse that fails", i, pan.times);
		pan.fault = None;
		checkglass("after the failure");
	}
	test = "mono full that fails";
	setfault(0xf7, Stuck, 0, 1);
	epdcleansoon(1);
	noise(1);
	run(30*Sec);
	if(pan.times || !epdok)
		bad("no failure, or panel given up", pan.times, epdok);
	checkglass("no recovery");
	settle();
}

/* a client that never stops drawing */
static void
testflushes(void)
{
	static int every[] = {20, 50, 100, 140};
	int i, n;

	for(i = 0; i < nelem(every); i++){
		test = "continuous drawing";
		settle();
		n = pan.painted;
		client.draw = tick;
		client.every = every[i]*Ms;
		client.next = now + 1000;
		client.left = 20*Sec/client.every;
		first = nextfirst = worst = 0;
		run(25*Sec);
		printf("test-epd:   drawing every %d ms for 20 s: %d images, "
			"longest wait of a drawing %d ms\n",
			every[i], pan.painted - n, (int)(worst/Ms));
		if(worst > 3000*Ms)	/* a full (1.7 s), a quiet window, a partial */
			bad("a drawing waited", every[i], worst/Ms);
		checkglass("after the drawing");
	}

	/* one interaction, one image */
	test = "burst";
	settle();
	n = pan.painted;
	client.every = 30*Ms;
	client.left = 8;
	client.next = now + 1000;
	run(1400*Ms);
	if(pan.painted != n + 1)
		bad("images of a burst", pan.painted - n, 1);
	checkglass("burst");

	/* drawings while a full runs, and past its end: one more image */
	test = "burst during a waveform";
	for(i = 0; i < 2; i++){
		settle();
		n = pan.painted;
		epdcleansoon(0);
		noise(0);
		client.every = 30*Ms;
		client.left = 10;
		client.next = now + (i ? 1600 : 1000)*Ms;	/* the full ends at ~1.7 s */
		run(5*Sec);
		if(pan.painted != n + 2)
			bad("images of a burst", pan.painted - n, 2);
		checkglass("burst");
	}
	settle();
}

/* the failures that /dev/faultctl makes: the same recovery as the model's */
static void
testfaultctl(void)
{
	static struct { int class, at, n; } f[] = {
		{FaultUpdate, 1, 1}, {FaultUpdate, 3, 1}, {FaultUpdate, 1, 2},
		{FaultWait, 1, 1}, {FaultWait, 3, 1}, {FaultWait, 6, 1}, {FaultWait, 3, 2},
		{FaultSpi, 1, 1}, {FaultSpi, 700, 1}, {FaultSpi, 1500, 1},
	};
	int i, spi, n, fails;

	spi = spihw;
	for(i = 0; i < nelem(f); i++){
		if(f[i].class == FaultSpi && !spi)
			continue;
		test = "faultctl";
		spihw = spi;
		spipins(spi);
		plain();
		noise(0);		/* the waveform is loaded: a partial has 6 waits */
		run(5*Sec);
		n = pan.nfull;
		fails = epdfails;
		fpoint.class = f[i].class;
		fpoint.at = f[i].at;
		fpoint.n = f[i].n;
		fpoint.hits = 0;
		noise(0);
		run(30*Sec);
		fpoint.class = -1;
		if(fpoint.hits != f[i].n || epdfails != fails + f[i].n)
			bad("the failures", i, epdfails - fails);
		if(pan.nfull == n || panelunk || !epdok || pan.hv)
			bad("no full after it", i, panelunk);
		checkglass("no recovery");
	}
	spihw = spi;
	spipins(spi);
	settle();
}

/* a screen left alone past the ends of the 32-bit clock (2^31, 2^32 us) */
static void
testrest(void)
{
	static int min[] = {10, 36, 50, 71, 72, 100};
	int i, n;

	for(i = 0; i < nelem(min); i++){
		test = "drawing after a rest";
		settle();
		n = nstuck;
		now += min[i]*60*(uvlong)Sec;
		block(0, 0, 8, 8, fb[0] ? 0 : 0xff);
		run(10*Sec);
		if(nstuck != n)
			bad("false alarm of a stuck kproc", min[i], nstuck - n);
		checkglass("the drawing");
	}
}

/* "shown N" and "blank 1" of /dev/epdctl, which wm/power sleeps with */
static char*
shown(int ms)
{
	char *e;

	waiting = 1;
	e = epdwaitshown(ms);
	waiting = 0;
	return e;
}

static void
testsleep(void)
{
	uvlong t;
	int i, n;

	test = "shown";
	settle();
	t = now;
	if(shown(1000) != nil || now - t > Ms)
		bad("waited with nothing drawn", (int)((now - t)/Ms), 0);
	epdcleansoon(1);
	noise(1);
	if(shown(20000) != nil)
		bad("not shown", 0, 0);
	checkglass("shown");

	test = "shown, after both tries failed";
	plain();
	n = epdfails;
	setfault(0xf7, Stuck, 0, 2);
	epdcleansoon(1);
	noise(0);
	if(shown(60000) != nil)
		bad("not shown", 0, 0);
	if(epdfails != n + 2)
		bad("failures", epdfails - n, 2);
	checkglass("shown");
	settle();

	test = "blank for the sleep";
	epdblank = 1;
	epdsleeplock();
	run(0);
	for(i = n = 0; i < PANELW*PANELH; i++)
		n += pan.glass[i] != 3;
	if(n)
		bad("not blank", n, 0);
	epdsleepunlock();
	run(10*Sec);
	checkglass("the wake");
	n = pan.nact;
	epdsleeplock();
	epdsleepunlock();
	run(1*Sec);
	if(pan.nact != n)
		bad("blank a second time", pan.nact - n, 0);
}

static void
testdead(void)
{
	uvlong t;
	int n;

	test = "dead panel";
	plain();
	setfault(Partial, Stuck, 0, 1);
	pan.fault = None;
	setfault(0xf7, Stuck, 0, 1<<30);
	epdcleansoon(1);
	noise(0);
	run(60*Sec);
	if(epdok)
		bad("still trying", 0, 0);
	noise(0);
	t = now;
	if(shown(20000) == nil || now - t > Ms)
		bad("shown on a dead panel, or waited for it", (int)((now - t)/Ms), 0);
	n = pan.nact;
	noise(0);
	run(600*(uvlong)Sec);
	if(pan.nact != n)
		bad("refreshes of a dead panel", pan.nact - n, 0);
}

int
main(int argc, char **argv)
{
	if(mmap((void*)0x60000000, 0x100000, PROT_READ|PROT_WRITE,
	    MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0) != (void*)0x60000000){
		printf("test-epd: no memory at the registers' address\n");
		return 1;
	}
	verbose = getenv("V") != nil;
	scrscale = argc > 1 ? atoi(argv[1]) : 2;
	W = PANELW/scrscale;
	H = PANELH/scrscale;
	memset(fb, 0xff, sizeof fb);
	garbage();

	if(argc > 2 && !(nodith = strcmp(argv[2], "nodith") == 0))
		maxmem = atoi(argv[2]);

	test = "boot";
	epdinit();
	if(!epdok)
		bad("epdinit", 0, 0);
	noise(!nodith);
	run(5*Sec);
	checkglass("first image");
	/* the clearing waveform, whatever was on the glass; no greys left on it */
	if(pan.nmono != 1 || pan.nfull != 1 + (dithfb == nil))	/* no map: greys, after the clear */
		bad("the first full", pan.nmono, pan.nfull);

	if(maxmem >= 0)
		testmem();
	else
		testimages();
	if(argc == 2){
		testflushes();
		testclean();
		testmonofull();
		testfaults();
		testfaultctl();
		testrest();
		testsleep();
		testdead();
	}
	if(nbad){
		printf("test-epd: %d FAILED\n", nbad);
		return 1;
	}
	printf("test-epd: ok (%d waveforms, %d s of panel time, %d bytes of buffers)\n",
		pan.nact, (int)(now/Sec), memsize);
	return 0;
}
