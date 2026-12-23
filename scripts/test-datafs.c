/*
 * Test of os/esp32s3/ramfs.c on the host: see test-datafs.sh.
 */
#include "flashsim.h"

static int flashwrok = 1;
static ulong flashwrbase, flashwrlen;
static int flashwrread(ulong o, void *a, ulong n) { return flashrgnread(flashwrbase, flashwrlen, o, a, n); }
static int flashwrprog(ulong o, void *a, ulong n) { return flashrgnprog(flashwrbase, flashwrlen, o, a, n); }
static int flashwrerase(ulong o, ulong n) { return flashrgnerase(flashwrbase, flashwrlen, o, n); }

#define long	int
#include "ramfs.c"
#undef long

/* ---- the user */
static void
boot(void)
{
	int i;

	for(i = 0; i < Maxnodes; i++){
		free(datafs.node[i].data);
#ifndef OLDFS
		free(datafs.node[i].old);
#endif
	}
	memset(&datafs, 0, sizeof datafs);
	ctlid = 0;
	nerrlab = nlocks = 0;
	datafsinit();
	if(nerrlab != 0 || nlocks != 0){
		printf("boot leaves %d error labels, %d locks\n", nerrlab, nlocks);
		exit(1);
	}
}

static Rnode*
lookup(char *name)
{
	return findchild(&datafs, &datafs.node[0], name);
}

static void
chanto(Chan *c, char *name)
{
	Rnode *n;

	memset(c, 0, sizeof *c);
	c->aux = &datafs;
	if(name == nil || (n = lookup(name)) == nil){
		c->qid.type = QTDIR;
		return;
	}
	c->qid.path = nodepath(n, nodeindex(&datafs, n));
}

enum { Trunc = 1, Create = 2, Append = 4 };

/* open or create, one write, close: returns 0 or -1 */
static int
put(char *name, void *p, int n, int how)
{
	Chan c;
	int r, open;
	Rnode *node;

	open = 0;
	if(waserror()){
		if(open)
			rclose(&c);
		return -1;
	}
	if(lookup(name) == nil){
		chanto(&c, nil);
		rcreate(&c, name, OWRITE, 0644);
	}else{
		chanto(&c, name);
		ropen(&c, OWRITE | (how & Trunc ? OTRUNC : 0));
	}
	open = 1;
	r = n;
	if(n > 0){
		node = lookup(name);
		r = rwrite(&c, p, n, how & Append ? node->length : 0);
	}
	poperror();
	rclose(&c);
	return r == n ? 0 : -1;
}

static int
del(char *name)
{
	Chan c;

	if(lookup(name) == nil)
		return -1;
	if(waserror())
		return -1;
	chanto(&c, name);
	rremove(&c);
	poperror();
	return 0;
}

static int
mv(char *old, char *new)
{
	Chan c;
	Dir d;

	if(lookup(old) == nil || waserror())
		return -1;
	chanto(&c, old);
	memset(&d, 0, sizeof d);
	d.name = new;
	d.mode = lookup(old)->perm;	/* unchanged: ~0UL has 64 bits here */
	d.length = ~0LL;
	rwstat(&c, (uchar*)&d, sizeof d);
	poperror();
	return 0;
}

static int
ctl(char *s)
{
	return put("ctl", s, strlen(s), 0);
}

/* ---- what the user has seen: a copy of the tree */
enum { Mfiles = 64 };
typedef struct { char name[KNAMELEN]; int len; uchar *data; } Mfile;
typedef struct { Mfile f[Mfiles]; int n; } Model;

static void
snap(Model *m)
{
	int i;
	Rnode *n;

	for(i = 0; i < m->n; i++)
		free(m->f[i].data);
	m->n = 0;
	for(i = 1; i < Maxnodes; i++){
		n = &datafs.node[i];
		if(!n->used || n->id == ctlid || n->isdir)
			continue;
		strcpy(m->f[m->n].name, n->name);
		m->f[m->n].len = n->length;
		m->f[m->n].data = malloc(n->length+1);
		memmove(m->f[m->n].data, n->data, n->length);
		m->n++;
	}
}

static Mfile*
mfind(Model *m, char *name)
{
	int i;

	for(i = 0; i < m->n; i++)
		if(strcmp(m->f[i].name, name) == 0)
			return &m->f[i];
	return nil;
}

/* is each file as in a or as in b?  why[] says what is not */
static char why[256];
static int
between(Model *now, Model *a, Model *b)
{
	Mfile *x, *y, *z;
	int i, k;
	Model *m;

	/* a renamed file has one of its names, and only one */
	if(mfind(b, "tarefas") && (mfind(now, "todo") != nil) == (mfind(now, "tarefas") != nil)){
		snprintf(why, sizeof why, "the renamed file has %s", mfind(now, "todo") ? "both names" : "no name");
		return 0;
	}
	for(k = 0; k < 3; k++){
		m = k == 0 ? now : k == 1 ? a : b;
		for(i = 0; i < m->n; i++){
			x = mfind(now, m->f[i].name);
			y = mfind(a, m->f[i].name);
			z = mfind(b, m->f[i].name);
			if(x == nil && (y == nil || z == nil))
				continue;
			if(x && y && x->len == y->len && memcmp(x->data, y->data, x->len) == 0)
				continue;
			if(x && z && x->len == z->len && memcmp(x->data, z->data, x->len) == 0)
				continue;
			/* a new file may be there and still empty */
			if(x && y == nil && z && x->len == 0)
				continue;
			/* an append of several records may be there in part */
			if(x && y && z && z->len > y->len && x->len > y->len && x->len < z->len &&
			   memcmp(z->data, x->data, x->len) == 0 && memcmp(z->data, y->data, y->len) == 0)
				continue;
			snprintf(why, sizeof why, "%s: %d bytes, was %d, would be %d",
				m->f[i].name, x ? x->len : -1, y ? y->len : -1, z ? z->len : -1);
			return 0;
		}
	}
	return 1;
}

static uchar text[1024*1024];

static void
fail(char *what)
{
	printf("test-datafs: %s: %s\n", what, why);
	exit(1);
}

static void
fresh(ulong len)
{
	flashwrlen = len;
	memset(flash, 0xff, sizeof flash);
	cutat = -1;
	boot();
}

/* the machine after a boot must work: write, reboot, compact, reboot */
static void
alive(char *what)
{
	static Model m, now;

	if(datafs.readonly || put("alive", "yes", 3, Trunc) < 0){
		snprintf(why, sizeof why, "/data takes no more writes");
		fail(what);
	}
	snap(&m);
	boot();
	snap(&now);
	if(!between(&now, &m, &m))
		fail(what);
	if(ctl("compact") < 0){
		snprintf(why, sizeof why, "cannot be compacted");
		fail(what);
	}
	boot();
	snap(&now);
	if(!between(&now, &m, &m))
		fail(what);
}

typedef struct { char *name; int (*fn)(void); } Step;

/*
 * Cut the power in every command of step(), in every way, starting from
 * the flash as it is now; and again in the recovery that follows.
 */
static void
cuteverywhere(char *what, int (*step)(void))
{
	static uchar img[Big];
	static Model before, after, now;
	volatile long i;
	volatile int mode, again, bad, ncase;
	long total;
	static char first[256];

	snap(&before);
	memmove(img, flash, flashwrlen);
	nops = 0;
	cutat = 1<<30;
	if(step() < 0){
		snprintf(why, sizeof why, "the operation fails: %s", errmsg);
		fail(what);
	}
	total = nops;
	cutat = -1;
	snap(&after);
	boot();
	snap(&now);
	if(!between(&now, &after, &after))
		fail(what);

	bad = ncase = 0;
	for(i = 0; i < total; i++)
		for(mode = 0; mode < 4; mode++){
			memmove(flash, img, flashwrlen);
			boot();
			rnd = i*4 + mode + 1;
			nops = 0;
			cutmode = mode;
			cutat = i;
			if(setjmp(powerloss) == 0)
				step();
			/* up to 3 more cuts, somewhere in the boots that follow */
			for(again = 0; again < 3; again++){
				nops = 0;
				cutmode = rand31()%4;
				cutat = rand31()%(again == 0 ? 8 : total/2 + 8);
				if(setjmp(powerloss) == 0){
					boot();
					break;
				}
			}
			cutat = -1;
			boot();
			ncase++;
			snap(&now);
			if(!between(&now, &before, &after)){
				if(bad++ == 0)
					strcpy(first, why);
				continue;
			}
			if(i%16 == mode || total < 200)
				alive(what);
		}
	if(bad){
		snprintf(why, sizeof why, "%d of %d power cuts lose data; first: %s", bad, ncase, first);
		fail(what);
	}
	printf("%s: %d power cuts, nothing lost\n", what, ncase);
	memmove(flash, img, flashwrlen);
	boot();
}

/* ---- the operations */
static int stepnew(void) { return put("wifinets", text+100, 700, Trunc); }
static int steprewrite(void) { return put("config", text+500, 900, Trunc); }
static int stepshorter(void) { return put("config", text+500, 20, Trunc); }
static int steplong(void) { return put("todo", text+3000, 20000, Trunc); }
static int stepappend(void) { return put("batlog", text+7, 5000, Append); }
static int stepempty(void) { return put("config", nil, 0, Trunc); }
static int stepremove(void) { return del("todo"); }
static int steprename(void) { return mv("todo", "tarefas"); }
static int stepcompact(void) { return ctl("compact"); }

static void
fill(int rewrites)
{
	int i;

	put("config", text, 300, Trunc);
	put("todo", text+2000, 9000, Trunc);
	put("batlog", text+50, 60, Append);
	put("keys", text+900, 2500, Trunc);
	for(i = 0; i < rewrites; i++)
		put("batlog", text+i, 2000, i%8 ? Append : Trunc);
}

static void
testwrites(void)
{
	int i;
	char what[64];
	static Step steps[] = {
		"new file", stepnew, "rewrite", steprewrite, "shorter", stepshorter,
		"long rewrite", steplong, "append", stepappend, "empty", stepempty,
		"remove", stepremove,
#ifndef OLDFS
		"rename", steprename,
#endif
	};
	int k;

	/* k moves the records to other places in their sectors */
	for(k = 0; k < 3; k++)
		for(i = 0; i < nelem(steps); i++){
			fresh(64*Sect);
			fill(k);
			put("pad", text, 1000*k + 200, Append);
			snprintf(what, sizeof what, "%s (%d)", steps[i].name, k);
			cuteverywhere(what, steps[i].fn);
		}
}

static void
testcompact(void)
{
	fresh(32*Sect);
	fill(18);
	cuteverywhere("compact", stepcompact);
}

/* a real size, cuts at random */
static void
testbig(void)
{
	static uchar img[Big];
	static Model before, now;
	char name[16];
	volatile int i;
	volatile long total;
	int k;

	fresh(Big);
	for(i = 0; i < 12; i++){
		snprintf(name, sizeof name, "f%d", i);
		put(name, text+i*100, 40000, Trunc);
	}
	for(i = 0; i < 260; i++)
		put("batlog", text+i, 3000, i%20 ? Append : Trunc);
	snap(&before);
	memmove(img, flash, Big);
	nops = 0;
	cutat = 1<<30;
	if(ctl("compact") < 0)
		fail("big compact");
	total = nops;
	for(i = 0; i < 60; i++){
		memmove(flash, img, Big);
		cutat = -1;
		boot();
		rnd = i+1;
		for(k = 0; k < 4; k++)
			rand31();
		nops = 0;
		cutmode = i%4;
		cutat = (rand31() + i*(total/60)) % total;
		if(setjmp(powerloss) == 0)
			ctl("compact");
		cutat = -1;
		boot();
		snap(&now);
		if(!between(&now, &before, &before))
			fail("big compact");
	}
	alive("big compact");
	printf("big compact: 60 power cuts in %d commands, nothing lost\n", (int)total);
}

/* fill the log: it must say so, keep everything, and compact */
static void
testfull(void)
{
	static Model m, now;
	int i, k, n, live;

	for(k = 0; k < 40; k++){
		fresh(64*Sect);
		live = k*4000;
		for(i = 0; i < live; i += 20000){
			char name[16];
			snprintf(name, sizeof name, "f%d", i/20000);
			if(put(name, text+i, live-i < 20000 ? live-i : 20000, Trunc) < 0)
				break;
		}
		for(n = 0; n < 5000; n++)
			if(put("config", text+n, 50 + n*37%1500, Trunc) < 0)
				break;
		if(n == 5000){
			snprintf(why, sizeof why, "never full");
			fail("full log");
		}
		snap(&m);
		boot();
		snap(&now);
		if(!between(&now, &m, &m))
			fail("full log");
		if(ctl("compact") < 0){
			snprintf(why, sizeof why, "cannot be compacted with %d bytes live", live);
			fail("full log");
		}
		boot();
		snap(&now);
		if(!between(&now, &m, &m))
			fail("full log, compacted");
		if(live < 80000)
			alive("full log");
	}
	printf("full log: compacts at every size, nothing lost\n");
}

/*
 * What older kernels leave: a log up to the last sector, a torn record at
 * the start of a sector, records of an older log after the end.
 */
static void
testlegacy(void)
{
	static Model m, now;
	ulong s, pos;
	uchar rec[Rechdr + Recmaxpay];
	int i;

	fresh(32*Sect);
	fill(3);
	pos = datafs.logsect + Sect;
	memset(flash+pos, 0x5a, 100);		/* torn first record */
	snap(&m);
	boot();
	snap(&now);
	if(!between(&now, &m, &m))
		fail("torn sector");
	alive("torn sector");

	/* stale records after the end do not come back */
	fresh(32*Sect);
	fill(12);
	memset(flash, 0xff, 3*Sect);		/* an old `compact', cut */
	boot();
	put("config", "new", 3, Trunc);
	for(i = 0; i < 9; i++)
		put("batlog", text, 3000, Trunc);
	snap(&m);
	boot();
	snap(&now);
	if(!between(&now, &m, &m))
		fail("stale log");
	alive("stale log");

	/* a damaged sector in the middle loses its records and no others */
	fresh(32*Sect);
	fill(0);
	put("c", nil, 0, 0);
	put("a", text, 3000, Trunc);
	s = datafs.logsect;
	put("b", text, 3000, Trunc);
	put("c", text+9, 3000, Trunc);
	flash[s+Sect+40] ^= 1;
	boot();
	if(lookup("a") == nil || lookup("a")->length != 3000 ||
	   lookup("c") == nil || lookup("c")->length != 3000){
		snprintf(why, sizeof why, "files after the damage are gone");
		fail("damaged sector");
	}
	alive("damaged sector");

#ifndef OLDFS
	/* filled to the last sector */
	fresh(32*Sect);
	fill(0);
	for(pos = datafs.logsect + Sect; pos < flashwrlen; pos += Sect){
		mkrec(rec, 0, Logwrite, lookup("batlog")->id, 0, 0, 0, nil, text+pos, 3000);
		flashrgnprog(flashwrbase, flashwrlen, pos, rec, Rechdr+3000);
	}
	boot();
	snap(&m);
	if(put("config", "x", 1, Trunc) == 0 || ctl("compact") == 0){
		snprintf(why, sizeof why, "went on with no room");
		fail("full old log");
	}
	snap(&now);
	if(!between(&now, &m, &m))
		fail("full old log");
	if(del("keys") < 0){
		snprintf(why, sizeof why, "cannot remove a file");
		fail("full old log");
	}
	snap(&m);
	if(ctl("compact force") < 0){
		snprintf(why, sizeof why, "compact force fails");
		fail("full old log");
	}
	boot();
	snap(&now);
	if(!between(&now, &m, &m))
		fail("full old log");
	alive("full old log");
#endif
	printf("old logs: read, repaired and written\n");
}

/* the errors of a rename, and a full directory under one */
static void
testrename(void)
{
#ifndef OLDFS
	Chan c;
	Rnode *d, *f;

	fresh(32*Sect);
	fill(0);
	why[0] = 0;
	if(mv("todo", "config") == 0 || mv("ctl", "x") == 0 || mv("todo", "a/b") == 0 ||
	   mv("todo", "..") == 0 || mv("todo", "a name that is much too long") == 0)
		snprintf(why, sizeof why, "a bad rename is taken");
	chanto(&c, nil);
	rcreate(&c, "app.new", OREAD, DMDIR|0755);
	rcreate(&c, "f", OWRITE, 0644);
	rwrite(&c, "in it", 5, 0);
	rclose(&c);
	if(mv("app.new", "app") < 0)
		snprintf(why, sizeof why, "cannot rename a directory");
	boot();
	d = lookup("app");
	f = d ? findchild(&datafs, d, "f") : nil;
	if(lookup("app.new") || f == nil || f->length != 5 || memcmp(f->data, "in it", 5) != 0)
		snprintf(why, sizeof why, "the directory did not keep its file");
	if(ctl("compact") < 0 || (boot(), lookup("app")) == nil)
		snprintf(why, sizeof why, "the new name is gone after a compact");
	if(why[0])
		fail("rename");
	alive("rename");
#endif
	printf("rename: ok\n");
}

/* a spot of the flash that does not program */
static void
testbadflash(void)
{
	static Model m, now;
	int i, r;

	for(i = 0; i < 6*Sect; i += 611){
		badbyte = i;
		fresh(32*Sect);
		fill(3);
		r = put("config", text+40, 800, Trunc);
		snap(&m);
		boot();
		snap(&now);
		if(!between(&now, &m, &m))
			fail("bad flash");
	}
	badbyte = -1;
	printf("bad flash: what was accepted is there after a boot\n");
}

static Step tests[] = {
	"writes", (int(*)(void))testwrites,
	"compact", (int(*)(void))testcompact,
	"big", (int(*)(void))testbig,
	"full", (int(*)(void))testfull,
	"legacy", (int(*)(void))testlegacy,
	"rename", (int(*)(void))testrename,
	"badflash", (int(*)(void))testbadflash,
};

int
main(int argc, char **argv)
{
	int i;

	setvbuf(stdout, nil, _IOLBF, 0);
	verbose = getenv("VERBOSE") != nil;
	for(i = 0; i < sizeof text; i++)
		text[i] = rand31();
	for(i = 0; i < nelem(tests); i++)
		if(argc > 1 && strcmp(argv[1], "list") == 0)
			printf("%s\n", tests[i].name);
		else if(argc < 2 || strcmp(argv[1], tests[i].name) == 0)
			tests[i].fn();
	return 0;
}
