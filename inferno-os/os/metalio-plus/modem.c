/*
 * The NT26 4G modem: an Ethernet interface (#l0) and /dev/modem.
 *
 * Both sides send frames: 4 bytes of header and an Ethernet packet or the
 * text of an AT command or reply.  Behind it the modem is a router that
 * gives us an address by DHCP.  Two lines say who is awake, low when it is:
 * MRDY is ours and SRDY the modem's.  Whoever wants to send pulls its own
 * down and waits for the other; who receives a frame acknowledges it with a
 * short pulse up.
 *
 * There is a process for what arrives, one for the packets that leave, and
 * one that gives the commands.  Only this last one waits for replies.
 *
 * The radio stays off until somebody writes `on' to /dev/modem.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "../port/netif.h"
#include "etherif.h"
#include "io.h"
#include "board.h"
#include "epd.h"

enum {
	Hdr		= 4,
	Maxframe	= 1600,
	Tether		= 0,			/* types of frame */
	Tat		= 1,

	Idlems		= 500,			/* then we let it sleep */
	Wakems		= 200,			/* for it to wake up */
	Ackms		= 100,			/* for its pulse */
	Ackus		= 50,			/* ours */
	Gapms		= 50,			/* no frame has such a pause */

	Findms		= 20000,		/* it starts with the board */
	Regms		= 60000,		/* to find a network */
	Retryms		= 60000,		/* after a failure */
	Readms		= 2000,			/* a read waits for news */

	Ok		= 0,			/* at() */
	Fail		= -1,
	Timeout		= -2,
};

/* the lines and the frames */
static struct {
	int	active;				/* MRDY is low */
	int	sending;
	ulong	last;				/* ms, when something went by */
	ulong	rxat;				/* ms, when bytes arrived */
	int	falls;				/* of SRDY */
	Rendez	r;				/* rxproc */
	Rendez	srdy;				/* who sends */
	QLock	tl;
	uchar	seq;
	uchar	out[Hdr+Maxframe];
	uchar	in[Hdr+Maxframe];
	int	nin;
	ulong	rx, tx, bad, noack, drop;
} line;

/* one command and its reply */
static struct {
	Rendez	r;
	int	waiting;
	int	done;
	int	result;
	int	n;
	char	reply[512];
} at;

static struct {
	Rendez	r;				/* modemproc */
	Lock	l;				/* want */
	struct {
		int	on;
		int	sim;			/* slot, or -1 */
		int	news;			/* a reader waits */
		char	at[128];
	} want;
	int	changed;

	QLock	rd;				/* one reader waits at a time */
	Rendez	rr;
	int	told;

	int	found;
	int	radio;				/* on, or not known */
	int	up;				/* packets go through */
	int	acked;				/* the handshake */
	int	stat;				/* registration, as in +CEREG */
	int	csq;
	char	*state;
	char	*why;
	char	rev[64];
	char	imei[20];
	char	iccid[24];
	char	oper[32];
	int	slot;
	char	reply[sizeof at.reply];		/* to the `at' of a user */
} modem = {
	.want.sim = -1,
	.radio = 1,
	.csq = 99,
	.slot = -1,
	.state = "starting",
};

static Ether	*ether;
static Rendez	txr;

static char	*slots[] = {"external", "internal"};

static ulong
nowms(void)
{
	return TK2MS(MACHP(0)->ticks);
}

/*
 * The lines.
 */

/* at splhi */
static void
awake(void)
{
	line.last = nowms();
	if(!line.active){
		line.active = 1;
		gpioset(BOARD_MODEM_MRDY, 0);
	}
}

static void
srdyintr(void)
{
	/* a pulse may be over by now, both of its edges in one interrupt */
	if(gpioget(BOARD_MODEM_SRDY) == 0){
		line.falls++;
		awake();
		wakeup(&line.srdy);
		wakeup(&line.r);
	}
}

static void
rxwake(void)
{
	line.rxat = nowms();
	wakeup(&line.r);
}

static int
isup(void *a)
{
	USED(a);
	return gpioget(BOARD_MODEM_SRDY) == 0;
}

static int
isacked(void *a)
{
	USED(a);
	return line.falls != 0;
}

static uchar
hdrsum(uchar *h)
{
	ulong s;

	s = h[0] + h[1] + h[2];
	return s>>8 ^ s ^ 3;
}

static void
sendframe(int type, void *p, int n)
{
	uchar *h;
	int s;

	qlock(&line.tl);
	h = line.out;
	h[0] = n;
	h[1] = line.seq++<<4 | n>>8;
	h[2] = type<<2;
	h[3] = hdrsum(h);
	memmove(h+Hdr, p, n);

	s = splhi();
	line.sending = 1;
	awake();
	splx(s);
	tsleep(&line.srdy, isup, nil, Wakems);
	/* asleep or not, it goes: the maker's firmware does the same */
	line.falls = 0;
	uartwrite(h, Hdr+n);
	tsleep(&line.srdy, isacked, nil, Ackms);
	line.tx++;
	s = splhi();
	line.sending = 0;
	if(line.falls != 0)
		awake();
	else{
		/* it may not have seen our line go down: do it again next time */
		line.noack++;
		line.active = 0;
		gpioset(BOARD_MODEM_MRDY, 1);
	}
	splx(s);
	qunlock(&line.tl);
}

/*
 * What arrives.
 */

static int
starts(char *s, char *t)
{
	return strncmp(s, t, strlen(t)) == 0;
}

/* +CEREG: stat[,"tac",...] by itself, or +CEREG: n,stat[,...] when asked */
static void
registration(char *p)
{
	int v;

	v = strtol(p, &p, 10);
	if(p[0] == ',' && p[1] >= '0' && p[1] <= '9')
		v = atoi(p+1);
	modem.stat = v;
}

static void
kick(void)
{
	modem.changed = 1;
	wakeup(&modem.r);
}

/* text from the modem: whole lines, a reply or something it says by itself */
static void
attext(char *p, int n)
{
	char s[sizeof at.reply], *l, *e;
	int end, result;

	if(n > sizeof s - 1)
		n = sizeof s - 1;
	memmove(s, p, n);
	s[n] = 0;
	if(at.waiting && at.n+n < sizeof at.reply){
		memmove(at.reply+at.n, s, n+1);
		at.n += n;
	}
	end = 0;
	result = Fail;
	for(l = s; *l != 0; l = e){
		for(e = l; *e != 0 && *e != '\r' && *e != '\n'; e++)
			;
		while(*e == '\r' || *e == '\n')
			*e++ = 0;
		if(strcmp(l, "OK") == 0){
			end = 1;
			result = Ok;
		}else if(strcmp(l, "ERROR") == 0 || starts(l, "+CME ERROR") || starts(l, "+CMS ERROR"))
			end = 1;
		else if(starts(l, "+CEREG:"))
			registration(l+7);
		else if(starts(l, "+ECRDY") && modem.up){
			/* it started again by itself */
			modem.up = 0;
			kick();
		}
	}
	if(at.waiting && end){
		at.result = result;
		at.waiting = 0;
		at.done = 1;
		wakeup(&at.r);
	}
}

static void
frame(int type, uchar *p, int n)
{
	static uchar ack[] = {0x53, 0x50, 0x49, 0x43, 0x01, 0x80};
	Block *b;

	line.rx++;
	if(type == Tat){
		attext((char*)p, n);
		return;
	}
	if(type != Tether)
		return;
	if(!modem.up){
		if(n >= sizeof ack && memcmp(p, ack, sizeof ack) == 0){
			modem.acked = 1;
			wakeup(&at.r);
		}
		return;
	}
	if(n < ETHERHDRSIZE || (b = iallocb(n)) == nil){
		line.drop++;
		return;
	}
	memmove(b->wp, p, n);
	b->wp += n;
	etheriq(ether, b, 1);
}

static void
input(void)
{
	uchar *h;
	int n, want, s;

	h = line.in;
	/* by the clock of the interrupt: this process may have been waiting */
	s = splhi();
	n = uartcount() == 0 && nowms() - line.rxat > Gapms;
	splx(s);
	if(line.nin > 0 && n){
		line.nin = 0;
		line.bad++;
	}
	for(;;){
		want = Hdr;
		if(line.nin >= Hdr)
			want += h[0] | (h[1]&0xf)<<8;
		n = uartread(h+line.nin, want-line.nin);
		if(n > 0){
			s = splhi();
			awake();
			splx(s);
		}
		line.nin += n;
		if(line.nin < want)
			return;
		if(want == Hdr){
			n = h[0] | (h[1]&0xf)<<8;
			if(h[3] != hdrsum(h) || n > Maxframe){
				/* lost: start again after what is there */
				while(uartread(h, sizeof line.in) > 0)
					;
				line.nin = 0;
				line.bad++;
				return;
			}
			if(n > 0)
				continue;
		}
		frame(h[2]>>2 & 3, h+Hdr, want-Hdr);
		line.nin = 0;
		s = splhi();
		gpioset(BOARD_MODEM_MRDY, 1);
		microdelay(Ackus);
		gpioset(BOARD_MODEM_MRDY, 0);
		splx(s);
	}
}

static int
rxready(void *a)
{
	USED(a);
	return uartcount() > 0;
}

static int
rxbusy(void *a)
{
	USED(a);
	return line.active || uartcount() > 0;
}

static void
rxproc(void *a)
{
	int s;

	USED(a);
	for(;;){
		if(line.active)
			tsleep(&line.r, rxready, nil, Idlems/5);
		else
			sleep(&line.r, rxbusy, nil);
		input();
		s = splhi();
		if(line.active && !line.sending && uartcount() == 0 && nowms()-line.last >= Idlems){
			line.active = 0;
			gpioset(BOARD_MODEM_MRDY, 1);
		}
		splx(s);
	}
}

/*
 * The network interface.
 */

static int
txready(void *a)
{
	return qlen(((Ether*)a)->oq) > 0;
}

static void
txproc(void *a)
{
	Ether *e;
	Block *b;

	e = a;
	for(;;){
		sleep(&txr, txready, e);
		while((b = qget(e->oq)) != nil){
			if(modem.up && BLEN(b) <= Maxframe)
				sendframe(Tether, b->rp, BLEN(b));
			else
				line.drop++;
			freeb(b);
		}
	}
}

static void
transmit(Ether *e)
{
	USED(e);
	wakeup(&txr);
}

static long
ifstat(Ether *e, void *a, long n, ulong off)
{
	char s[128];

	USED(e);
	/* link and rssi are for the tray, as the Sticky's WiFi has them */
	snprint(s, sizeof s, "link %d\nrssi %d\nrx %lud tx %lud bad %lud lost %lud noack %lud drop %lud\n",
		modem.up, modem.csq <= 31 ? 2*modem.csq - 113 : 0,
		line.rx, line.tx, line.bad, uartlost(), line.noack, line.drop);
	return readstr(off, a, n, s);
}

static int
reset(Ether *e)
{
	/* only the modem sees it */
	static uchar ea[Eaddrlen] = {0x02, 0x00, 0x5e, 0x10, 0x00, 0x04};

	memmove(e->ea, ea, Eaddrlen);
	e->mbps = 2;
	e->transmit = transmit;
	e->ifstat = ifstat;
	e->arg = e;
	ether = e;
	return 0;
}

void
modemlink(void)
{
	addethercard("NT26", reset);
}

/*
 * Commands.  All of these run in modemproc.
 */

static int
atdone(void *a)
{
	USED(a);
	return at.done;
}

static int
command(char *cmd, int ms)
{
	char s[sizeof modem.want.at + 2];
	int n;

	n = snprint(s, sizeof s, "%s\r", cmd);
	at.n = 0;
	at.reply[0] = 0;
	at.done = 0;
	at.result = Timeout;
	at.waiting = 1;
	sendframe(Tat, s, n);
	tsleep(&at.r, atdone, nil, ms);
	at.waiting = 0;
	return at.result;
}

static void
pause(int ms)
{
	tsleep(&up->sleep, return0, nil, ms);
}

static int
persist(char *cmd, int ms, int tries)
{
	int r;

	for(;;){
		r = command(cmd, ms);
		if(r == Ok || --tries <= 0)
			return r;
		pause(100);
	}
}

/* the text after key in the last reply, to the end of the line or a quote */
static int
value(char *key, char *to, int n)
{
	char *p, *e;

	p = strstr(at.reply, key);
	if(p == nil)
		return -1;
	for(p += strlen(key); *p == ' ' || *p == '"' || *p == '\r' || *p == '\n'; p++)
		;
	for(e = p; *e != 0 && *e != '"' && *e != '\r' && *e != '\n'; e++)
		;
	if(e == p)
		return -1;
	if(n > e-p+1)
		n = e-p+1;
	memmove(to, p, n-1);
	to[n-1] = 0;
	return 0;
}

static int
find(void)
{
	static int bauds[] = {2000000, 3000000};	/* the maker's, and the module's */
	ulong t;
	int i;

	t = nowms();
	for(i = 0; nowms()-t < Findms; i++){
		uartbaud(bauds[i%nelem(bauds)]);
		if(persist("AT", 500, 2) == Ok){
			print("modem: found at %d baud\n", bauds[i%nelem(bauds)]);
			return 0;
		}
	}
	return -1;
}

static void
identify(void)
{
	if(command("AT+CGMR", 1000) == Ok && value("+CGMR:", modem.rev, sizeof modem.rev) < 0)
		value("\r\n", modem.rev, sizeof modem.rev);
	if(command("AT+CGSN=1", 1000) == Ok)
		value("+CGSN:", modem.imei, sizeof modem.imei);
	if(modem.rev[0] != 0)
		print("modem: %s\n", modem.rev);
}

static void
readsignal(void)
{
	char *p;

	if(command("AT+CSQ", 500) == Ok && (p = strstr(at.reply, "+CSQ:")) != nil)
		modem.csq = atoi(p+5);
}

/* the lines of the reply, without the empty ones */
static void
keepreply(void)
{
	char *p, *q;

	q = modem.reply;
	for(p = at.reply; *p != 0; p++)
		if(*p != '\r' && (*p != '\n' || q > modem.reply && q[-1] != '\n'))
			*q++ = *p;
	if(q > modem.reply && q[-1] == '\n')
		q--;
	*q = 0;
}

static void
readslot(void)
{
	char s[8];

	if(command("AT+ECSIMCFG?", 3000) == Ok && value("\"SimSlot\",", s, sizeof s) == 0
	&& (s[0] == '0' || s[0] == '1'))
		modem.slot = s[0]-'0';
}

static int
radiooff(void)
{
	modem.up = 0;
	ether->link = 0;
	modem.stat = 0;
	modem.csq = 99;
	modem.oper[0] = 0;
	if(persist("AT+CFUN=0", 8000, 3) != Ok)
		return -1;
	modem.radio = 0;
	return 0;
}

/* somebody asked for something else */
static int
stop(void)
{
	return !modem.want.on || modem.want.sim >= 0;
}

/* what a user asked, and what a read shows */
static void
service(void)
{
	char s[sizeof modem.want.at];

	lock(&modem.l);
	strcpy(s, modem.want.at);
	modem.want.at[0] = 0;
	unlock(&modem.l);
	if(s[0] != 0){
		if(command(s, 5000) == Timeout)
			strcpy(modem.reply, "no reply");
		else
			keepreply();
	}
	if(!modem.want.news)
		return;
	if(modem.radio && modem.found){
		readsignal();
		/* +COPS: mode,format,"operator",act */
		if(command("AT+COPS?", 1000) == Ok)
			value("\"", modem.oper, sizeof modem.oper);
	}
	modem.want.news = 0;
	modem.told = 1;
	wakeup(&modem.rr);
}

static int
handshaken(void *a)
{
	USED(a);
	return modem.acked;
}

static char	Undone[] = "stopped";

/* nil, or why not */
static char*
connect(void)
{
	static uchar hello[] = {0x53, 0x50, 0x49, 0x43, 0x02, 0x04, 0x0C, 0, 0, 0, 0, 0};
	ulong t;
	char *p;
	int i;

	modem.state = "starting";
	/* the modem keeps this one, and the maker's firmware asks the same */
	if(command("AT+ECNETCFG?", 1000) != Ok || strstr(at.reply, "+ECNETCFG: \"nat\",1") == nil){
		persist("AT+ECPCFG=\"usbCtrl\",1", 1000, 3);
		if(persist("AT+ECNETCFG=\"nat\",1,\"192.168.10.2\"", 1000, 3) != Ok)
			return "cannot set its network";
		command("AT+ECRST", 500);
		pause(1500);
		if(persist("AT", 500, 20) != Ok)
			return "did not come back from a reset";
	}
	modem.radio = 1;
	if(command("AT+CFUN=1", 12000) != Ok)
		return "the radio does not start";

	for(i = 0;; i++){
		if(stop())
			return Undone;
		if(command("AT+CPIN?", 1000) == Ok && strstr(at.reply, "+CPIN: READY") != nil)
			break;
		if(strstr(at.reply, "+CPIN: SIM PIN") != nil)
			return "the SIM asks for a PIN";
		if(strstr(at.reply, "+CME ERROR: 10") != nil || i == 9)
			return "no SIM";
		pause(1000);
	}
	readslot();
	if(command("AT+ECICCID", 1000) == Ok)
		value("+ECICCID:", modem.iccid, sizeof modem.iccid);

	modem.state = "searching";
	modem.stat = 0;
	command("AT+CEREG=2", 1000);
	t = nowms();
	for(;;){
		if(stop())
			return Undone;
		command("AT+CEREG?", 1000);
		if(modem.stat == 1 || modem.stat == 5)
			break;
		if(modem.stat == 3)
			return "the network refused it";
		if(nowms()-t >= Regms)
			return "no network";
		service();
		pause(1000);
	}

	/* +ECNETDEVCTL: a,b,c,state */
	p = nil;
	if(command("AT+ECNETDEVCTL?", 1000) == Ok && (p = strstr(at.reply, "+ECNETDEVCTL:")) != nil)
		for(i = 0; i < 3 && p != nil; i++)
			if((p = strchr(p, ',')) != nil)
				p++;
	if(p == nil || atoi(p) != 1){
		if(command("AT+ECNETDEVCTL=2,1,1", 5000) != Ok)
			return "its network does not start";
		modem.acked = 0;
		sendframe(Tether, hello, sizeof hello);
		tsleep(&at.r, handshaken, nil, 5000);
		if(!modem.acked)
			return "no handshake";
	}
	/* let it sleep after 3 s */
	if(command("AT+ECSCLKEX=1,3,30", 1000) != Ok)
		print("modem: it will not sleep\n");
	readsignal();
	modem.up = 1;
	ether->link = 1;
	return nil;
}

static int
changed(void *a)
{
	USED(a);
	return modem.changed;
}

static void
modemproc(void *a)
{
	char s[32];
	int sim, failed;

	USED(a);
	for(;;){
		modem.changed = 0;
		failed = 0;
		if(!modem.found){
			if(find() == 0){
				modem.found = 1;
				identify();
				readslot();
			}else{
				modem.state = "absent";
				print("modem: no answer\n");
			}
		}
		if(modem.found){
			lock(&modem.l);
			sim = modem.want.sim;
			modem.want.sim = -1;
			unlock(&modem.l);
			if(sim >= 0){
				modem.iccid[0] = 0;
				radiooff();
				pause(500);
				snprint(s, sizeof s, "AT+ECSIMCFG=SimSlot,%d", sim);
				if(persist(s, 3000, 3) != Ok)
					print("modem: cannot change the SIM\n");
				pause(500);
				readslot();
			}
			if(modem.want.on && !modem.up){
				modem.why = connect();
				if(modem.why == Undone)
					continue;
				if(modem.why != nil){
					modem.state = "failed";
					failed = 1;
				}
				print("modem: %s\n", failed ? modem.why : "connected");
			}
			if(!modem.want.on){
				if(modem.radio && radiooff() < 0){
					modem.why = "the radio does not stop";
					failed = 1;
				}else
					modem.why = nil;
				modem.state = "off";
			}
		}
		service();
		if(failed)
			tsleep(&modem.r, changed, nil, Retryms);
		else
			sleep(&modem.r, changed, nil);
	}
}

/*
 * /dev/modem
 */

static int
told(void *a)
{
	USED(a);
	return modem.told;
}

long
modemread(void *a, long n, ulong off)
{
	char *s, *p, *e, *st;

	if(off == 0){
		qlock(&modem.rd);
		if(waserror()){
			qunlock(&modem.rd);
			nexterror();
		}
		modem.told = 0;
		modem.want.news = 1;
		kick();
		tsleep(&modem.rr, told, nil, Readms);
		poperror();
		qunlock(&modem.rd);
	}
	st = modem.state;
	if(modem.up)
		st = modem.stat == 1 || modem.stat == 5 ? "connected" : "searching";
	s = smalloc(READSTR);
	if(waserror()){
		free(s);
		nexterror();
	}
	p = s;
	e = s+READSTR;
	p = seprint(p, e, "state %s\n", st);
	if(modem.why != nil)
		p = seprint(p, e, "reason %s\n", modem.why);
	if(modem.up && modem.stat == 5)
		p = seprint(p, e, "roaming\n");
	if(modem.oper[0] != 0)
		p = seprint(p, e, "operator %s\n", modem.oper);
	if(modem.csq >= 0 && modem.csq <= 31)
		p = seprint(p, e, "signal %d dBm\n", 2*modem.csq - 113);
	if(modem.slot >= 0)
		p = seprint(p, e, "sim %s %s\n", slots[modem.slot], modem.iccid);
	if(modem.rev[0] != 0)
		p = seprint(p, e, "firmware %s\n", modem.rev);
	if(modem.imei[0] != 0)
		p = seprint(p, e, "imei %s\n", modem.imei);
	if(modem.reply[0] != 0)
		seprint(p, e, "reply %s\n", modem.reply);
	n = readstr(off, a, n, s);
	poperror();
	free(s);
	return n;
}

/* on, off, sim external, sim internal, at COMMAND */
void
modemctl(char *s)
{
	char *f[3];
	int nf, i;

	if(starts(s, "at ") || starts(s, "at\t")){
		s += 3;
		i = strlen(s);
		while(i > 0 && (s[i-1] == '\n' || s[i-1] == '\r'))
			s[--i] = 0;
		if(i == 0 || i >= sizeof modem.want.at)
			error(Ebadarg);
		lock(&modem.l);
		strcpy(modem.want.at, s);
		unlock(&modem.l);
		kick();
		return;
	}
	nf = tokenize(s, f, nelem(f));
	if(nf == 1 && strcmp(f[0], "on") == 0)
		modem.want.on = 1;
	else if(nf == 1 && strcmp(f[0], "off") == 0)
		modem.want.on = 0;
	else if(nf == 2 && strcmp(f[0], "sim") == 0){
		for(i = 0; i < nelem(slots); i++)
			if(strcmp(f[1], slots[i]) == 0)
				break;
		if(i == nelem(slots))
			error(Ebadarg);
		modem.want.sim = i;
	}else
		error(Ebadarg);
	kick();
}

/*
 * Until here these pads are UART0's, the console: from now on it is only
 * on the USB.
 */
void
modeminit(void)
{
	gpioset(BOARD_MODEM_MRDY, 1);
	gpioout(BOARD_MODEM_MRDY, Siggpio);
	gpioin(BOARD_MODEM_SRDY);
	uartinit(BOARD_MODEM_UART, BOARD_MODEM_TX, BOARD_MODEM_RX, 2000000, rxwake);
	kproc("modemrx", rxproc, nil, 0);
	kproc("modemtx", txproc, ether, 0);
	gpiointr(BOARD_MODEM_SRDY, srdyintr);
	kproc("modem", modemproc, nil, 0);
}
