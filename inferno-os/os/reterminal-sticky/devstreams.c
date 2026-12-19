/*
 * #Y -- metric streams: the Sticky's measurements as timed events.
 *
 * The boot binds it after /mnt (bind -a '#Y' /mnt), so it shows up as
 *
 *   /mnt/streams/ctl       one line per stream, and the commands below
 *   /mnt/streams/battery   pct mV mA mAh C        (BQ27220)
 *   /mnt/streams/th        C %                    (SHT40)
 *   /mnt/streams/imu       ax ay az gx gy gz      (g, deg/s; LSM6DS3TR-C)
 *   /mnt/streams/mem       sramK psramK           (used, as /dev/memstat)
 *   /mnt/streams/cpu       busy% MHz              (Dis VM busy since the
 *                                                  last sample, CPU clock)
 *
 * Reading a stream gives the samples kept in RAM (the last Ringcap),
 * oldest first, one line per event: the time in epoch seconds, then
 * the values separated by blanks.
 *
 *   % cat /mnt/streams/battery
 *   1766112000 63 3871 -182 472 25.4
 *   1766112060 63 3870 -180 471 25.4
 *
 * Writing to an open stream narrows what the next read gives (and
 * rewinds it): "since T" only the events after time T, "last N" only
 * the last N.  A graph reads the whole stream once and then, every
 * refresh, only what came since the last time it saw.
 *
 * /mnt/streams/ctl takes one command per line:
 *
 *   th 300           sample th every 300 s (also 5m, 1h); 0 stops it.
 *                    The history stays readable until "clear".
 *   rec th on|off    also append the samples to /data/streams/th
 *   clear th         empty the RAM history
 *   sync             write the pending samples to /data now
 *
 * Period and rec are saved in /data/streams/ctl and applied at boot,
 * and a recorded stream starts the boot with its /data history in RAM,
 * so a graph survives a reboot (or a dead battery).  With no saved
 * config only battery runs, every 60 s, in RAM only.
 *
 * Why it is cheap: there is no kproc.  Sampling rides on the kernel's
 * beat (beat.c, beathook; every 5 s in balanced, 10 s in saver), the
 * same hook that already reads the battery once a minute; a stream
 * that is not due costs a compare.  A sample is one I2C read (battery
 * reuses the read bqbeat made, if it is under 30 s old) and a few
 * words in a PSRAM ring, allocated the first time the stream runs.  Nothing is drawn and
 * nothing wakes up on its own: readers pull.  The resolution is the
 * beat, so a period shorter than that samples once a beat.
 *
 * Recording is batched because /data is an append-only log on the
 * flash (ramfs.c): every write costs a 64-byte record header, the log
 * is 1.94 MB and is only reclaimed by an explicit `echo compact >
 * /data/ctl'.  The samples gather in a 2 KB buffer per stream and go
 * out as one record when it is full, once an hour, on "sync", or every
 * sample once the battery is down to 3% while discharging.  Each file
 * is capped at Filemax and then starts over (as /data/batlog).  For
 * scale: battery every 60 s is ~40 KB of log a day.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "kernel.h"

enum {
	Maxv		= 6,		/* values per event */
	Ringcap		= 1440,		/* events in RAM per stream (24 h at 1/min) */
	Recbuf		= 2048,		/* pending /data bytes per stream */
	Recflush	= 1900,		/* flush at this much: 2 records a 4 KB sector */
	Flushms		= 60*60*1000,	/* and at least once an hour */
	Filemax		= 64*1024,	/* /data/streams/<name> cap */
	Lowpct		= 3,		/* flush every sample under this charge */
	Linemax		= 128,

	Qtop		= 0,		/* "#Y": holds streams/ */
	Qdir,				/* streams/ */
	Qctl,
	Qstream,			/* Qstream+i: streams[i] */
};

typedef struct Stream Stream;
struct Stream {
	char	*name;
	char	*fields;
	int	nv;
	int	div[Maxv];		/* print divisor: 1, 10 or 1000 */
	int	(*sample)(int*);	/* fills nv values; <0 = no sample */
	int	defperiod;		/* s, with no saved config */

	int	period;			/* s; 0 = off */
	int	rec;			/* also append to /data/streams/<name> */
	ulong	lastms;			/* last sample (ticks ms) */
	ulong	nerr;			/* samples that failed */

	ulong	*ring;			/* Ringcap * (1+nv) words: t, v... */
	ulong	seq;			/* events ever put (next slot) */

	char	*rbuf;			/* pending /data text */
	int	rlen;
	ulong	rms;			/* when rbuf got its first byte */
};

typedef struct Cursor Cursor;
struct Cursor {
	ulong	next;			/* next seq to format */
	ulong	since;			/* skip events with t <= since */
	ulong	last;			/* 0, or start at seq-last */
	vlong	off;			/* file offset after the last read */
	char	line[Linemax];
	int	lp, ln;			/* unread part of line */
};

static int	sbattery(int*);
static int	sth(int*);
static int	simu(int*);
static int	smem(int*);
static int	scpu(int*);

static Stream streams[] = {
	{ "battery", "pct mV mA mAh C", 5, {1, 1, 1, 1, 10}, sbattery, 60 },
	{ "th", "C %", 2, {10, 10}, sth, 0 },
	{ "imu", "ax ay az gx gy gz", 6, {1000, 1000, 1000, 1000, 1000, 1000}, simu, 0 },
	{ "mem", "sramK psramK", 2, {1, 1}, smem, 0 },
	{ "cpu", "busy% MHz", 2, {1, 1}, scpu, 0 },
};

static QLock	slock;		/* streams[], rings, buffers */
static int	sloading;	/* applying the saved config: do not save it */
static int	slow;		/* battery under Lowpct, discharging */

static ulong
nowms(void)
{
	return TK2MS(MACHP(0)->ticks);
}

/* ------------------------------------------------------------------ */
/* samplers (the console kproc, from the beat; no error())            */

static int
sbattery(int *v)
{
	Bq27220 b;

	if(!bqok)
		return -1;
	/* bqbeat read the gauge a moment ago on most beats that get here */
	if(bq27220last(&b, 30*1000) < 0 && bq27220read(&b) < 0)
		return -1;
	v[0] = b.pct;
	v[1] = b.mv;
	v[2] = b.ma;
	v[3] = b.remmah;
	v[4] = b.tempc10;
	slow = b.pct <= Lowpct && b.ma < 0;
	return 0;
}

static int
sth(int *v)
{
	if(!thok || thread(&v[0], &v[1]) < 0)
		return -1;
	return 0;
}

static int
simu(int *v)
{
	if(!imuok || imuread(&v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) < 0)
		return -1;
	return 0;
}

static int
smem(int *v)
{
	ulong su, st, pu, pt;

	memstat(&su, &st, &pu, &pt);
	v[0] = (su + 1023) / 1024;
	v[1] = (pu + 1023) / 1024;
	return 0;
}

static int
scpu(int *v)
{
	static ulong lastms;
	static uvlong lastidle;
	ulong now, dt, idle;
	int busy;

	now = nowms();
	dt = now - lastms;
	idle = (ulong)((disidleus - lastidle) / 1000);
	busy = -1;
	if(lastms != 0 && dt > 0){
		if(idle > dt)
			idle = dt;
		busy = 100 - (int)(idle * 100 / dt);
	}
	lastms = now;
	lastidle = disidleus;
	if(busy < 0)
		return -1;	/* the first call only sets the base */
	v[0] = busy;
	v[1] = clockmhz;
	return 0;
}

/* ------------------------------------------------------------------ */
/* text                                                                */

static char*
fmtv(char *p, char *e, int v, int div)
{
	char *sg;

	if(div == 1)
		return seprint(p, e, " %d", v);
	sg = "";
	if(v < 0){
		sg = "-";
		v = -v;
	}
	if(div == 10)
		return seprint(p, e, " %s%d.%d", sg, v/10, v%10);
	return seprint(p, e, " %s%d.%.3d", sg, v/1000, v%1000);
}

static int
fmtline(Stream *s, ulong *r, char *buf, int n)
{
	char *p, *e;
	int i;

	p = buf;
	e = buf + n;
	p = seprint(p, e, "%lud", r[0]);
	for(i = 0; i < s->nv; i++)
		p = fmtv(p, e, (int)r[1+i], s->div[i]);
	p = seprint(p, e, "\n");
	return p - buf;
}

/* "-12.3" scaled by div (10 -> -123); returns the end or nil */
static char*
parsev(char *s, int div, int *v)
{
	int neg, x, f, d;

	while(*s == ' ' || *s == '\t')
		s++;
	neg = 0;
	if(*s == '-'){
		neg = 1;
		s++;
	}
	if(*s < '0' || *s > '9')
		return nil;
	x = 0;
	while(*s >= '0' && *s <= '9')
		x = x*10 + *s++ - '0';
	f = 0;
	d = div;
	if(*s == '.'){
		s++;
		while(*s >= '0' && *s <= '9'){
			if(d > 1){
				d /= 10;
				f += (*s - '0') * d;
			}
			s++;
		}
	}
	x = x*div + f;
	*v = neg ? -x : x;
	return s;
}

/* ------------------------------------------------------------------ */
/* ring and /data                                                      */

static int
ringalloc(Stream *s)
{
	if(s->ring == nil){
		s->ring = malloc(Ringcap * (1+s->nv) * sizeof(ulong));
		if(s->ring == nil)
			return -1;
		s->seq = 0;
	}
	return 0;
}

static ulong
oldest(Stream *s)
{
	return s->seq > Ringcap ? s->seq - Ringcap : 0;
}

static ulong*
slot(Stream *s, ulong seq)
{
	return s->ring + (seq % Ringcap) * (1+s->nv);
}

static void
ringput(Stream *s, ulong t, int *v)
{
	ulong *r;
	int i;

	r = slot(s, s->seq);
	r[0] = t;
	for(i = 0; i < s->nv; i++)
		r[1+i] = v[i];
	s->seq++;
}

static void
recflush(Stream *s)
{
	char name[KNAMELEN+8];

	if(s->rlen == 0)
		return;
	snprint(name, sizeof name, "streams/%s", s->name);
	if(datalog(name, s->rbuf, s->rlen, Filemax) < 0)
		s->nerr++;	/* /data missing or full: these lines are lost */
	s->rlen = 0;
}

static void
recput(Stream *s, ulong *r)
{
	char line[Linemax];
	int n;

	if(s->rbuf == nil && (s->rbuf = malloc(Recbuf)) == nil)
		return;
	n = fmtline(s, r, line, sizeof line);
	if(s->rlen + n > Recbuf)
		recflush(s);
	if(s->rlen == 0)
		s->rms = nowms();
	memmove(s->rbuf + s->rlen, line, n);
	s->rlen += n;
	if(s->rlen >= Recflush || slow)
		recflush(s);
}

/*
 * Once a beat, from the console kproc (beathook).  The battery log of
 * bq27220.c rode on the hook before; it still runs first.
 */
void
streamsbeat(void)
{
	Stream *s;
	ulong now, t;
	int v[Maxv], i;

	bqbeat();
	if(!canqlock(&slock))
		return;		/* a reader or ctl holds it: next beat */
	now = nowms();
	t = seconds();
	for(i = 0; i < nelem(streams); i++){
		s = &streams[i];
		if(s->rlen > 0 && now - s->rms >= Flushms)
			recflush(s);
		if(s->period <= 0)
			continue;
		/* due half a beat early, so 60 s on a 5 s beat is 60 s, not 65 */
		if(s->lastms != 0 && now - s->lastms + beatperiodms/2 < (ulong)s->period*1000)
			continue;
		s->lastms = now;
		if(now == 0)
			s->lastms = 1;
		memset(v, 0, sizeof v);
		if(s->sample(v) < 0){
			s->nerr++;
			continue;
		}
		if(ringalloc(s) < 0)
			continue;
		ringput(s, t, v);
		if(s->rec)
			recput(s, slot(s, s->seq - 1));
	}
	qunlock(&slock);
}

/* the file's lines into the ring (boot, for recorded streams) */
static void
loadhistory(Stream *s)
{
	char path[64], *buf, *p, *e, *q;
	int fd, n, m, i, v[Maxv];
	ulong t;

	snprint(path, sizeof path, "/data/streams/%s", s->name);
	buf = nil;
	fd = -1;
	if(waserror()){
		if(fd >= 0)
			kclose(fd);
		free(buf);
		return;
	}
	if((fd = kopen(path, OREAD)) < 0)
		error("none");
	if((buf = malloc(Filemax+1)) == nil)
		error(Enomem);
	n = 0;
	while(n < Filemax && (m = kread(fd, buf+n, Filemax-n)) > 0)
		n += m;
	buf[n] = 0;
	if(ringalloc(s) < 0)
		error(Enomem);
	for(p = buf; p < buf+n; p = e+1){
		if((e = strchr(p, '\n')) == nil)
			break;
		*e = 0;
		t = strtoul(p, &q, 10);
		if(q == p)
			continue;
		for(i = 0; i < s->nv; i++)
			if((q = parsev(q, s->div[i], &v[i])) == nil)
				break;
		if(i == s->nv)
			ringput(s, t, v);
	}
	poperror();
	kclose(fd);
	free(buf);
}

/* ------------------------------------------------------------------ */
/* config                                                              */

static void
mkstreamsdir(void)
{
	int fd;

	if(waserror())
		return;		/* exists, or no /data */
	fd = kcreate("/data/streams", OREAD, DMDIR|0775);
	if(fd >= 0)
		kclose(fd);
	poperror();
}

/* /data/streams/ctl: the commands that rebuild the config (slock held) */
static void
savecfg(void)
{
	char buf[256], *p, *e;
	Stream *s;
	int fd, i;

	if(sloading)
		return;
	p = buf;
	e = buf + sizeof buf;
	for(i = 0; i < nelem(streams); i++){
		s = &streams[i];
		p = seprint(p, e, "%s %d\n", s->name, s->period);
		if(s->rec)
			p = seprint(p, e, "rec %s on\n", s->name);
	}
	mkstreamsdir();
	fd = -1;
	if(waserror()){
		if(fd >= 0)
			kclose(fd);
		print("streams: /data/streams/ctl not saved: %s\n", up->env->errstr);
		return;
	}
	fd = kopen("/data/streams/ctl", OWRITE|OTRUNC);
	if(fd < 0)
		fd = kcreate("/data/streams/ctl", OWRITE, 0664);
	if(fd < 0)
		error(up->env->errstr);
	kwrite(fd, buf, p - buf);
	poperror();
	kclose(fd);
}

static Stream*
lookup(char *name)
{
	int i;

	for(i = 0; i < nelem(streams); i++)
		if(strcmp(streams[i].name, name) == 0)
			return &streams[i];
	return nil;
}

/* "60", "90s", "5m", "1h" -> seconds, or -1 */
static int
period(char *a)
{
	char *e;
	long v;

	v = strtol(a, &e, 10);
	if(e == a || v < 0)
		return -1;
	switch(*e){
	case 0:
	case 's':
		break;
	case 'm':
		v *= 60;
		break;
	case 'h':
		v *= 3600;
		break;
	default:
		return -1;
	}
	if(v > 7*24*3600)
		return -1;
	return v;
}

static char Eusage[] = "streams: use \"<stream> <period>\", \"rec <stream> on|off\", \"clear <stream>\" or \"sync\"";

/* one command; slock held */
static void
ctlcmd(char *line)
{
	char *f[4];
	Stream *s;
	int nf, p, i, save;

	nf = tokenize(line, f, nelem(f));
	if(nf == 0)
		return;
	save = 0;
	if(strcmp(f[0], "sync") == 0 && nf == 1){
		for(i = 0; i < nelem(streams); i++)
			recflush(&streams[i]);
		return;
	}
	if(strcmp(f[0], "rec") == 0 && nf == 3){
		if((s = lookup(f[1])) == nil)
			error("streams: no such stream");
		if(strcmp(f[2], "on") == 0)
			s->rec = 1;
		else if(strcmp(f[2], "off") == 0){
			recflush(s);
			s->rec = 0;
		}else
			error(Eusage);
		save = 1;
	}else if(strcmp(f[0], "clear") == 0 && nf == 2){
		if((s = lookup(f[1])) == nil)
			error("streams: no such stream");
		s->seq = 0;
	}else if(nf == 2 && (s = lookup(f[0])) != nil){
		if((p = period(f[1])) < 0)
			error("streams: period is seconds (or 5m, 1h), 0 stops");
		s->period = p;
		s->lastms = 0;		/* the first sample comes at the next beat */
		save = 1;
	}else
		error(Eusage);
	if(save)
		savecfg();
}

static void
ctlwrite(char *buf)
{
	char *p, *e;

	for(p = buf; *p != 0; p = e){
		if((e = strchr(p, '\n')) != nil)
			*e++ = 0;
		else
			e = p + strlen(p);
		ctlcmd(p);
	}
}

static long
ctlread(char *a, long n, vlong off)
{
	char buf[512], *p, *e;
	Stream *s;
	ulong cnt;
	int i;

	p = buf;
	e = buf + sizeof buf;
	qlock(&slock);
	for(i = 0; i < nelem(streams); i++){
		s = &streams[i];
		cnt = s->ring == nil ? 0 : s->seq - oldest(s);
		p = seprint(p, e, "%s period=%d rec=%s n=%lud/%d err=%lud fields=%s\n",
			s->name, s->period, s->rec ? "on" : "off",
			cnt, Ringcap, s->nerr, s->fields);
	}
	qunlock(&slock);
	return readstr(off, a, n, buf);
}

/*
 * Called once from boardinit, after /data is mounted: the defaults,
 * the saved config, the recorded history, and the bind on /mnt.
 */
void
streamsinit(void)
{
	char buf[256];
	Stream *s;
	int fd, n, i;

	for(i = 0; i < nelem(streams); i++)
		streams[i].period = streams[i].defperiod;
	qlock(&slock);
	sloading = 1;
	fd = -1;
	if(!waserror()){
		if((fd = kopen("/data/streams/ctl", OREAD)) >= 0){
			n = kread(fd, buf, sizeof buf - 1);
			if(n > 0){
				buf[n] = 0;
				ctlwrite(buf);
			}
		}
		poperror();
	}else
		print("streams: /data/streams/ctl: %s\n", up->env->errstr);
	if(fd >= 0)
		kclose(fd);
	sloading = 0;
	for(i = 0; i < nelem(streams); i++){
		s = &streams[i];
		if(s->rec)
			loadhistory(s);
	}
	qunlock(&slock);
	if(kbind("#Y", "/mnt", MAFTER) < 0)
		print("streams: bind #Y /mnt: %s\n", up->env->errstr);
}

/* ------------------------------------------------------------------ */
/* device                                                              */

static int
streamsgen(Chan *c, char *name, Dirtab *tab, int ntab, int i, Dir *dp)
{
	Qid q;

	USED(name, tab, ntab);
	if(i == DEVDOTDOT){
		mkqid(&q, Qtop, 0, QTDIR);
		devdir(c, q, "#Y", 0, eve, DMDIR|0555, dp);
		return 1;
	}
	if((ulong)c->qid.path == Qtop){
		if(i != 0)
			return -1;
		mkqid(&q, Qdir, 0, QTDIR);
		devdir(c, q, "streams", 0, eve, DMDIR|0555, dp);
		return 1;
	}
	/* streams/ and the files in it (devstat asks with the file) */
	if(i == 0){
		mkqid(&q, Qctl, 0, QTFILE);
		devdir(c, q, "ctl", 0, eve, 0666, dp);
		return 1;
	}
	i--;
	if(i >= nelem(streams))
		return -1;
	mkqid(&q, Qstream+i, 0, QTFILE);
	devdir(c, q, streams[i].name, 0, eve, 0666, dp);
	return 1;
}

static Chan*
streamsattach(char *spec)
{
	return devattach('Y', spec);
}

static Walkqid*
streamswalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, nil, 0, streamsgen);
}

static int
streamsstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, nil, 0, streamsgen);
}

static Chan*
streamsopen(Chan *c, int omode)
{
	Cursor *cu;

	c = devopen(c, omode, nil, 0, streamsgen);
	if((ulong)c->qid.path >= Qstream){
		cu = malloc(sizeof *cu);
		if(cu == nil){
			c->flag &= ~COPEN;
			error(Enomem);
		}
		c->aux = cu;
	}
	return c;
}

static void
streamsclose(Chan *c)
{
	if((c->flag & COPEN) && (ulong)c->qid.path >= Qstream){
		free(c->aux);
		c->aux = nil;
	}
}

/* position the cursor at the first event the read should give */
static void
rewind(Stream *s, Cursor *cu)
{
	ulong first;

	first = oldest(s);
	if(cu->last != 0 && s->seq - first > cu->last)
		first = s->seq - cu->last;
	cu->next = first;
	cu->lp = cu->ln = 0;
	cu->off = 0;
}

static long
streamread(Stream *s, Cursor *cu, char *a, long n, vlong off)
{
	ulong *r;
	long done;
	int m;

	qlock(&slock);
	if(s->ring == nil){
		qunlock(&slock);
		return 0;
	}
	if(off == 0 || off != cu->off)
		rewind(s, cu);		/* reads are sequential; a seek starts over */
	done = 0;
	while(done < n){
		if(cu->lp == cu->ln){
			if(cu->next < oldest(s))
				cu->next = oldest(s);	/* overrun while reading */
			if(cu->next >= s->seq)
				break;
			r = slot(s, cu->next++);
			if(cu->since != 0 && r[0] <= cu->since)
				continue;
			cu->ln = fmtline(s, r, cu->line, sizeof cu->line);
			cu->lp = 0;
		}
		m = cu->ln - cu->lp;
		if(m > n - done)
			m = n - done;
		memmove(a + done, cu->line + cu->lp, m);
		cu->lp += m;
		done += m;
	}
	cu->off = off + done;
	qunlock(&slock);
	return done;
}

static long
streamsread(Chan *c, void *a, long n, vlong off)
{
	ulong q;

	q = c->qid.path;
	if(c->qid.type & QTDIR)
		return devdirread(c, a, n, nil, 0, streamsgen);
	if(q == Qctl)
		return ctlread(a, n, off);
	if(q >= Qstream && q < Qstream + nelem(streams))
		return streamread(&streams[q - Qstream], c->aux, a, n, off);
	error(Egreg);
	return 0;
}

static long
streamswrite(Chan *c, void *va, long n, vlong off)
{
	char buf[256], *f[3];
	Cursor *cu;
	ulong q;
	int nf;

	USED(off);
	if(n >= (long)sizeof buf)
		error(Etoobig);
	memmove(buf, va, n);
	buf[n] = 0;
	q = c->qid.path;
	if(q == Qctl){
		qlock(&slock);
		if(waserror()){
			qunlock(&slock);
			nexterror();
		}
		ctlwrite(buf);
		poperror();
		qunlock(&slock);
		return n;
	}
	if(q >= Qstream && q < Qstream + nelem(streams)){
		cu = c->aux;
		nf = tokenize(buf, f, nelem(f));
		if(nf == 2 && strcmp(f[0], "since") == 0){
			cu->since = strtoul(f[1], nil, 10);
			cu->last = 0;
		}else if(nf == 2 && strcmp(f[0], "last") == 0){
			cu->last = strtoul(f[1], nil, 10);
			cu->since = 0;
		}else if(nf == 1 && strcmp(f[0], "all") == 0)
			cu->since = cu->last = 0;
		else
			error("streams: use \"since <time>\", \"last <n>\" or \"all\"");
		cu->off = -1;		/* the next read starts over */
		return n;
	}
	error(Eperm);
	return 0;
}

Dev streamsdevtab = {
	'Y',
	"streams",

	devreset,
	devinit,
	devshutdown,
	streamsattach,
	streamswalk,
	streamsstat,
	streamsopen,
	devcreate,
	streamsclose,
	streamsread,
	devbread,
	streamswrite,
	devbwrite,
	devremove,
	devwstat,
};
