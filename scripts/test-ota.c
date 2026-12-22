/*
 * Test of os/esp32s3/ota.c on the host: see test-ota.sh.
 *
 * bootloader() is what ESP-IDF v5.5.6 does with otadata, with app rollback
 * on (components/bootloader_support/src/bootloader_utility.c), writes to
 * the flash included: the power can go there too.
 */
#include "flashsim.h"
#include <sys/mman.h>

/* ---- the rest of the kernel ota.c needs */
typedef struct { int x; } Rendez;
typedef struct { ulong ticks; } Mach;
static Mach mach, *m = &mach;
static int flashok = 1, flashappsub;
int rootfsfull;
static jmp_buf rebooted;
static char Ebadctl[] = "bad ctl", Ebadusefd[] = "bad fd", Einuse[] = "in use",
	Eio[] = "io", Egreg[] = "greg", Enomem[] = "nomem";
#define TK2SEC(t)	((t)/100)
#define delay(n)
#define sleep(...)
#define tsleep(...)
#define return0		0
#define kproc(...)
#define readstr(...)	0
#define smalloc		malloc
#define strtoul		(ulong)strtoul
#define kernversion()	"test"
#define seprint(p, e, ...)	((p) + snprintf(p, (e)-(p), __VA_ARGS__))
#define devgen		nil
#define devcreate	nil
#define devremove	nil
#define devwstat	nil
static void reboot(void) { longjmp(rebooted, 1); }
static int
getfields(char *s, char **f, int max, int mflag, char *sep)
{
	int n;

	for(n = 0; n < max && (f[n] = strtok(n ? nil : s, sep)) != nil; n++)
		;
	return n;
}

/* small partitions: otadata, two kernels, two root FSs, /data */
enum { Seloff = 0xd000, App = 0x10000, Applen = 0x4000, Root = 0x20000,
	Rootlen = 0x4000, Data = 0x40000, Datalen = 0x2000, Imglen = 0x3000 };
static int
flashfind(int type, int sub, char *label, ulong *off, ulong *len, int *subp)
{
	if(type == 0){
		*off = App + (sub-0x10)*Applen;
		*len = Applen;
	}else{
		*off = Seloff;
		*len = 2*Sect;
	}
	return 0;
}
static int
flashpart(char *name, ulong *off, ulong *len)
{
	*off = Root + (name[6]-'0')*Rootlen;
	*len = Rootlen;
	return 0;
}

/* SHA-256 with the interface of libsec, as the kernel's */
enum { SHA256dlen = 32 };
typedef struct { ulong h[8]; uchar b[64]; uvlong len; } DigestState;
static ulong shak[64], shah[8];

/* the constants: the roots of the first primes, 32 bits of the fraction */
static ulong
rootfrac(int p, int cube)
{
	unsigned __int128 lo, hi, x, r, n;

	/* the largest x with x^2 <= p<<64, or x^3 <= p<<96 */
	n = (unsigned __int128)p << (cube ? 96 : 64);
	for(lo = 0, hi = (unsigned __int128)1 << 37; hi - lo > 1; ){
		x = (lo + hi)/2;
		r = cube ? x*x*x : x*x;
		if(r <= n)
			lo = x;
		else
			hi = x;
	}
	return (ulong)lo;
}

static void
shainit(void)
{
	int p, i, n;

	for(n = 0, p = 2; n < 64; p++){
		for(i = 2; i < p && p%i; i++)
			;
		if(i < p)
			continue;
		if(n < 8)
			shah[n] = rootfrac(p, 0);
		shak[n++] = rootfrac(p, 1);
	}
}

#define ROR(x, n)	((x)>>(n) | (x)<<(32-(n)))
static void
shablock(ulong *h, uchar *p)
{
	ulong w[64], v[8], t1, t2;
	int i;

	for(i = 0; i < 16; i++)
		w[i] = (ulong)p[4*i]<<24 | p[4*i+1]<<16 | p[4*i+2]<<8 | p[4*i+3];
	for(; i < 64; i++)
		w[i] = w[i-16] + w[i-7] +
			(ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ w[i-15]>>3) +
			(ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ w[i-2]>>10);
	memmove(v, h, sizeof v);
	for(i = 0; i < 64; i++){
		t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) +
			((v[4]&v[5]) ^ (~v[4]&v[6])) + shak[i] + w[i];
		t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) +
			((v[0]&v[1]) ^ (v[0]&v[2]) ^ (v[1]&v[2]));
		memmove(v+1, v, 7*sizeof v[0]);
		v[4] += t1;
		v[0] = t1 + t2;
	}
	for(i = 0; i < 8; i++)
		h[i] += v[i];
}

static DigestState*
sha256(uchar *p, ulong n, uchar *digest, DigestState *s)
{
	uvlong bits;
	uchar c;
	int i;

	if(s == nil){
		s = calloc(1, sizeof *s);
		memmove(s->h, shah, sizeof s->h);
	}
	for(; n > 0; n--){
		s->b[s->len++%64] = *p++;
		if(s->len%64 == 0)
			shablock(s->h, s->b);
	}
	if(digest == nil)
		return s;
	bits = s->len*8;
	c = 0x80;
	do{
		sha256(&c, 1, nil, s);
		c = 0;
	}while(s->len%64 != 56);
	for(i = 7; i >= 0; i--){
		c = bits>>(8*i);
		sha256(&c, 1, nil, s);
	}
	for(i = 0; i < 32; i++)
		digest[i] = s->h[i/4]>>(24 - 8*(i%4));
	free(s);
	return nil;
}

#define KEYRING	1
#define long	int
#include "ota.c"
#undef long

/* ---- images: version v is in both, so that a mixed pair shows */
static uchar kern[4][Imglen], root[4][Imglen];
static void
mkimages(void)
{
	int v, i;
	ulong s, segl;
	uchar *k, *r, x;

	for(v = 1; v < 4; v++){
		k = kern[v];
		r = root[v];
		for(i = 0; i < Imglen; i++){
			k[i] = rand31();
			r[i] = rand31();
		}
		memset(k, 0, IMGHDR);
		k[0] = IMGMAGIC;
		k[1] = 1;
		k[12] = CHIPS3;
		k[23] = 1;		/* a SHA-256 at the end */
		segl = Imglen - IMGHDR - SEGHDR - 16 - SHA256dlen;
		put32(k+IMGHDR+4, segl);
		put32(k+IMGHDR+SEGHDR, APPDESCMAGIC);
		k[IMGHDR+SEGHDR+4] = v;
		x = 0xEF;
		for(i = 0; i < segl; i++)
			x ^= k[IMGHDR+SEGHDR+i];
		k[Imglen-SHA256dlen-1] = x;
		sha256(k, Imglen-SHA256dlen, k+Imglen-SHA256dlen, nil);
		memset(r, 0xff, RFSHDR);	/* no check covers all of the header */
		put32(r, RFSMAGIC);
		put32(r+4, RFSVERSION);
		put32(r+24, RFSHDR);
		put32(r+28, Imglen);
		put32(r+32, Imglen-RFSHDR);
		r[RFSHDR] = v;
		s = 0;
		for(i = RFSHDR; i < Imglen; i++)
			s = s*31 + r[i];
		put32(r+20, s);
	}
}

static int
kernin(int slot)
{
	int v;

	for(v = 1; v < 4; v++)
		if(memcmp(flash + App + slot*Applen, kern[v], Imglen) == 0)
			return v;
	return 0;
}

static int
rootin(int slot)
{
	int v;

	for(v = 1; v < 4; v++)
		if(memcmp(flash + Root + slot*Rootlen, root[v], Imglen) == 0)
			return v;
	return 0;
}

/* ---- the bootloader: the slot it boots, -1 none */
static void
blwrite(int i, Otasel *s)
{
	flashrgnerase(Seloff, 2*Sect, i*Sect, Sect);
	flashrgnprog(Seloff, 2*Sect, i*Sect, s, sizeof *s);
}

static int
blinvalid(Otasel *s)
{
	return s->seq == ~0U || s->state == StInvalid || s->state == StAborted;
}

static int
bootloader(void)
{
	Otasel s[2];
	int i, a, index, blank, ok[2];

	for(i = 0; i < 2; i++)
		memmove(&s[i], flash + Seloff + i*Sect, sizeof s[i]);
	blank = 0;
	for(i = 0; i < 2; i++)
		if(s[i].state == StPending){
			s[i].state = StAborted;
			blwrite(i, &s[i]);
		}
	if(blinvalid(&s[0]) && blinvalid(&s[1])){
		index = 0;
		blank = (s[0].seq == ~0U || s[0].crc != selcrc(s[0].seq)) &&
			(s[1].seq == ~0U || s[1].crc != selcrc(s[1].seq));
	}else{
		for(i = 0; i < 2; i++)
			ok[i] = !blinvalid(&s[i]) && s[i].crc == selcrc(s[i].seq);
		a = ok[0] && ok[1] ? s[1].seq > s[0].seq : ok[0] ? 0 : ok[1] ? 1 : -1;
		index = -1;
		if(a >= 0){
			index = (s[a].seq - 1) % 2;
			if(s[a].state == StNew){
				s[a].state = StPending;
				blwrite(a, &s[a]);
			}
		}
	}
	/* from there down, then up */
	for(i = index; i >= 0; i--)
		if(kernin(i))
			goto Boot;
	for(i = index+1; i < 2; i++)
		if(kernin(i))
			goto Boot;
	return -1;
Boot:
	if(blank){
		memset(&s[0], 0xff, sizeof s[0]);
		s[0].seq = i+1;
		s[0].state = StValid;
		s[0].crc = selcrc(s[0].seq);
		blwrite(0, &s[0]);
	}
	return i;
}

/* ---- the machine */
static char why[256];
static uchar userdata[Datalen];

static void
fail(char *what)
{
	int i;
	Otasel s;

	printf("test-ota: %s: %s\n", what, why);
	for(i = 0; i < 2; i++){
		memmove(&s, flash + Seloff + i*Sect, sizeof s);
		printf("otadata %d: seq %x state %x crc %x (%s)\n", i, s.seq, s.state,
			s.crc, s.crc == selcrc(s.seq) ? "good" : "bad");
	}
	exit(1);
}

/* power on: the version that runs, 0 when nothing does */
static int
poweron(void)
{
	int slot, tries;

	for(tries = 0; tries < 6; tries++){
		slot = bootloader();
		if(slot < 0)
			return 0;
		memset(&ota, 0, sizeof ota);
		nerrlab = 0;
		flashappsub = 0x10 + slot;
		rootfsfull = kernin(slot) == rootin(slot);
		if(setjmp(rebooted) == 0){
			otainit();
			return rootfsfull ? kernin(slot) : 0;
		}
	}
	return 0;
}

static int
ctl(char *s)
{
	char b[64];

	strcpy(b, s);
	if(waserror())
		return -1;
	otactl(b);
	poperror();
	return 0;
}

static int
writeimg(int q, uchar *img)
{
	Chan c;
	int i, n;

	if(waserror())
		return -1;
	memset(&c, 0, sizeof c);
	c.qid.path = q;
	otaopen(&c, OWRITE);
	for(i = 0; i < Imglen; i += n){
		n = 1500;
		if(n > Imglen - i)
			n = Imglen - i;
		otawrite(&c, img+i, n, i);
	}
	otaclose(&c);
	poperror();
	return 0;
}

/* ---- what the user does, on version 1 with version 2 as the new one */
static int
install(int v)
{
	return writeimg(Qkernel, kern[v]) < 0 || writeimg(Qrootfs, root[v]) < 0 ? -1 : 0;
}
static int opinstall(void) { return install(2); }
static int opcommit(void) { return ctl("commit"); }
static int opcancel(void) { return ctl("cancel"); }
static int opconfirm(void) { return ctl("confirm"); }
static int oprollback(void) { return setjmp(rebooted) == 0 ? ctl("rollback") : 0; }
static int oprewrite(void) { return install(3); }
static int opboot(void) { return poweron() ? 0 : -1; }

typedef struct {
	char *name;
	char *before;	/* i install, c commit, b boot, k keep (confirm) */
	int (*op)(void);
	int run1, run2;	/* versions that may run after a cut */
	int trial2;	/* may the second one run without being on trial? */
} Case;

static Case cases[] = {
	"writing the new version",	"",	opinstall,	1, 1, 1,
	"commit",			"i",	opcommit,	1, 2, 0,
	"cancel",			"ic",	opcancel,	1, 2, 0,
	"writing over a commit",	"ic",	oprewrite,	1, 2, 0,
	"first boot",			"ic",	opboot,		1, 2, 0,
	"confirm",			"icb",	opconfirm,	1, 2, 1,
	"rollback in the trial",	"icb",	oprollback,	1, 1, 1,
	"boot after the trial",		"icb",	opboot,		1, 1, 1,
	"boot after the confirm",	"icbk",	opboot,		2, 2, 1,
	"rollback after the confirm",	"icbk",	oprollback,	1, 2, 1,
	"the next update",		"icbk",	oprewrite,	2, 2, 1,
};

static void
prepare(int slot, char *before)
{
	Otasel s;

	cutat = -1;
	memset(flash, 0xff, Data + Datalen);
	memmove(flash + App + slot*Applen, kern[1], Imglen);
	memmove(flash + Root + slot*Rootlen, root[1], Imglen);
	memmove(flash + Data, userdata, Datalen);
	if(slot == 1){
		memset(&s, 0xff, sizeof s);
		s.seq = 2;
		s.state = StValid;
		s.crc = selcrc(2);
		memmove(flash + Seloff + Sect, &s, sizeof s);
	}
	if(poweron() != 1)
		goto Bad;
	for(; *before; before++)
		if((*before == 'i' && install(2) < 0) || (*before == 'c' && opcommit() < 0) ||
		   (*before == 'b' && poweron() != 2) || (*before == 'k' && opconfirm() < 0))
			goto Bad;
	return;
Bad:
	snprintf(why, sizeof why, "cannot get there: %s", errmsg);
	fail("prepare");
}

static int
trycase(Case *c, int slot)
{
	static uchar img[Data+Datalen];
	static char first[256];
	volatile int i, mode, nmode, again, total, ncase, bad, v, trial;
	int k;

	prepare(slot, c->before);
	/* the RAM of the kernel is the same at every try, as the flash */
	memmove(img, flash, sizeof img);
	nops = 0;
	cutat = 1<<30;
	if(c->op() < 0){
		snprintf(why, sizeof why, "it fails: %s", errmsg);
		fail(c->name);
	}
	total = nops;
	ncase = bad = 0;
	/* the few commands on otadata decide what boots: more ways to cut them */
	nmode = total < 200 ? 200 : 6;
	for(i = 0; i < total; i++)
		for(mode = 0; mode < nmode; mode++){
			prepare(slot, c->before);
			if(memcmp(img, flash, sizeof img) != 0){
				snprintf(why, sizeof why, "not the same flash twice");
				fail(c->name);
			}
			rnd = i*nmode + mode + 1;
			for(k = 0; k < 4; k++)
				rand31();
			nops = 0;
			cutmode = mode < 5 ? mode : mode%2 ? 4 : 2;
			cutat = i;
			if(setjmp(powerloss) == 0)
				c->op();
			/* and up to 2 more cuts in the boots that follow */
			v = 0;
			for(again = 0; again < 3; again++){
				nops = 0;
				cutmode = rand31()%5;
				cutat = again < 2 && mode%2 ? rand31()%4 : 1<<30;
				if(setjmp(powerloss) == 0){
					v = poweron();
					break;
				}
			}
			cutat = -1;
			ncase++;
			why[0] = 0;
			trial = ota.trial;
			if(v == 0)
				snprintf(why, sizeof why, "nothing boots");
			else if(v != c->run1 && v != c->run2)
				snprintf(why, sizeof why, "version %d runs", v);
			else if(v == c->run2 && !c->trial2 && !trial)
				snprintf(why, sizeof why, "the new version runs for good, with no trial");
			else if(memcmp(flash + Data, userdata, Datalen) != 0)
				snprintf(why, sizeof why, "/data changed");
			else if(trial && poweron() != 1)
				snprintf(why, sizeof why, "the trial does not end in the old version");
			else if(!trial && poweron() != v)
				snprintf(why, sizeof why, "the next boot changes version");
			/* a slot in pieces is not taken */
			else if(!trial && opcommit() == 0 &&
			    (kernin(!ota.run) == 0 || rootin(!ota.run) == 0))
				snprintf(why, sizeof why, "commit takes a slot half written");
			/* the way forward is open: update again from here */
			else if(install(3) < 0 || opcommit() < 0 || poweron() != 3 ||
			    opconfirm() < 0 || poweron() != 3)
				snprintf(why, sizeof why, "cannot update again: %s", errmsg);
			if(why[0] && bad++ == 0)
				snprintf(first, sizeof first, "command %d, cut %d: %s", i, mode, why);
		}
	if(bad)
		printf("test-ota: FAIL %s, from slot %d: %d of %d power cuts; first: %s\n",
			c->name, slot, bad, ncase, first);
	else
		printf("%s, from slot %d: %d power cuts, ok\n", c->name, slot, ncase);
	return bad;
}

int
main(void)
{
	int i, bad;
	uchar dg[SHA256dlen];

	setvbuf(stdout, nil, _IOLBF, 0);
	verbose = getenv("VERBOSE") != nil;
	/* the RTC watchdog's registers */
	if(mmap((void*)0x60008000, 0x1000, PROT_READ|PROT_WRITE,
	    MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0) == MAP_FAILED){
		perror("mmap");
		return 1;
	}
	shainit();
	sha256((uchar*)"abc", 3, dg, nil);
	if(memcmp(dg, "\xba\x78\x16\xbf\x8f\x01\xcf\xea", 8) != 0){
		printf("test-ota: the SHA-256 of the test is wrong\n");
		return 1;
	}
	mkimages();
	for(i = 0; i < Datalen; i++)
		userdata[i] = rand31();
	bad = 0;
	for(i = 0; i < nelem(cases); i++)
		bad += trycase(&cases[i], 0) + trycase(&cases[i], 1);
	return bad != 0;
}
