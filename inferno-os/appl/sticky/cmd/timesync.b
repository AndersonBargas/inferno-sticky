implement Timesync;

#
# timesync -- the Sticky's wall clock from the network (SNTP, RFC 4330).
#
# The kernel starts its wall clock from the PCF8563 at boot (rtc.c).
# timesync asks an NTP server for the time (only asks: it serves
# nobody) and writes the answer to
#
#	/dev/time	the kernel's clock, microseconds since 1970, UTC
#	/dev/rtc	the PCF8563, "YYYY-MM-DD HH:MM:SS" in UTC, so the
#			next boot starts at the right time without the network
#
# The clock and the chip hold UTC; the time zone is only applied when
# the time is shown (Daytime and /locale/timezone).
#
# It is not a cron job.  wm/wmstart starts it once, with the network,
# and it is one process that sleeps, blocked, until something wakes it:
#
#	- its own timer, when the next sync is due;
#	- a write to /chan/timesync ("sync" from Virgil or the shell);
#	- the answer of the sync it started.
#
# Blocked, it costs no CPU and no wakeup: the kernel's timer runs it
# again at the time.  Light sleep stops the clock that Sys->sleep counts
# in, but sleep.c adds the time slept back to it, so a sync due during
# a sleep runs at the wake.
#
# A sync runs at start, and then every `every' seconds.  One that fails
# (no address yet, no answer) is tried again in 15 s, then 30 s, 1 min,
# ... up to 10 min, never later than the period: that is how it waits
# for the WiFi to get an address at boot.  A server that says no (a
# kiss-o'-death: RATE, DENY) is asked again only after the 10 min.
#
# Settings, from /data/config (docs/settings.md; Virgil writes them):
#
#	ntp=pool.ntp.org	the server (a name or an address)
#	ntpsync=6h		every 6h (s, m, h or d; 5m to 24d), boot (only
#				at start, until one works) or off (only on
#				"sync")
#
# /chan/timesync:
#
#	read	server pool.ntp.org
#		every 6h
#		synced 1766160000	the last sync (UTC seconds), 0 never
#		ago 120			seconds since it, -1 never
#		next 21480		seconds to the next one, -1 none
#		stratum 2  rtt 45  step 3	of the last answer (ms, s)
#		busy 1			a sync is running
#		error no answer from pool.ntp.org	the last attempt failed
#
#	write	sync		sync now; the write returns when it is done
#				(an error if it failed)
#		every <p>	change the period, until the next boot
#		server <name>	change the server, until the next boot
#
# Usage:
#
#	timesync [-d] [-e every] [server]	start the service and return
#	timesync -1 [server]			one sync now, then exit
#

include "sys.m";
	sys: Sys;

include "draw.m";

include "dial.m";
	dial: Dial;

include "daytime.m";
	daytime: Daytime;

include "sysset.m";
	ss: Sysset;

include "arg.m";

Timesync: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

Chan: con "timesync";		# in /chan
Defserver: con "pool.ntp.org";
Defevery: con 6*3600;
Off: con -1;			# every: only on "sync"
Boot: con 0;			# every: once at start
Minevery: con 5*60;		# be polite to the pool
Maxevery: con 24*86400;		# the milliseconds must fit an int

Ntpepoch: con big 2208988800;	# seconds from 1900 to 1970
Floor: con 1735689600;		# 2025-01-01: an answer before this is wrong
Tries: con 3;
Wait: con 4*1000;		# ms for each answer
Retry0: con 15;			# s, the first retry after a failure
Retrymax: con 10*60;

Ans: adt {
	t:	big;	# UTC microseconds when the answer arrived
	rtt:	int;	# ms
	stratum:	int;
};

stderr: ref Sys->FD;
debug := 0;
server := Defserver;
every := Defevery;

# the last sync and the last attempt
synced := 0;		# UTC seconds, 0 never
syncms := 0;		# Sys->millisec of it
rtt := 0;
stratum := 0;
step := 0;
lasterr := "";
nfail := 0;
kod := 0;		# the last failure was the server telling us off

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);
	dial = load Dial Dial->PATH;
	daytime = load Daytime Daytime->PATH;
	if(dial == nil || daytime == nil){
		sys->fprint(stderr, "timesync: cannot load modules: %r\n");
		raise "fail:load";
	}
	ss = load Sysset Sysset->PATH;
	if(ss != nil){
		ss->init();
		if((s := ss->get("ntp")) != nil)
			server = s;
		if((s = ss->get("ntpsync")) != nil){
			(n, e) := parseevery(s);
			if(e != nil)
				sys->fprint(stderr, "timesync: ntpsync=%s: %s\n", s, e);
			else
				every = n;
		}
	}

	once := 0;
	arg := load Arg Arg->PATH;
	arg->init(argv);
	arg->setusage("timesync [-1d] [-e every] [server]");
	while((o := arg->opt()) != 0)
		case o {
		'1' =>
			once = 1;
		'd' =>
			debug++;
		'e' =>
			(n, e) := parseevery(arg->earg());
			if(e != nil){
				sys->fprint(stderr, "timesync: %s\n", e);
				raise "fail:usage";
			}
			every = n;
		* =>
			arg->usage();
		}
	argv = arg->argv();
	if(len argv > 1)
		arg->usage();
	if(argv != nil)
		server = hd argv;
	arg = nil;

	if(once){
		if((e := sync()) != nil){
			sys->fprint(stderr, "timesync: %s\n", e);
			raise "fail:"+e;
		}
		return;
	}

	if(sys->open("/chan/"+Chan, Sys->OREAD) != nil){
		sys->fprint(stderr, "timesync: already running (/chan/%s)\n", Chan);
		return;
	}
	fio := sys->file2chan("/chan", Chan);
	if(fio == nil){
		sys->fprint(stderr, "timesync: file2chan /chan/%s: %r\n", Chan);
		raise "fail:file2chan";
	}
	sys->print("timesync: %s every %s\n", server, fmtevery(every));
	spawn serve(fio);
}

#
# The service: one process, blocked in the alt below.
#

# Sys->millisec is negative half of the time (from 24.8 days up to 49.7),
# so no value of it can say "none"
due := 0;		# Sys->millisec of the next sync
duearmed := 0;		# there is a next sync
timerpid := 0;
timergen := 0;

serve(fio: ref Sys->FileIO)
{
	sys->pctl(Sys->NEWPGRP, nil);
	tick := chan of int;
	done := chan of string;
	busy := 0;
	waiting: list of Sys->Rwrite;	# "sync" writes, answered at the end

	if(every != Off)
		setdue(sys->millisec());
	arm(tick);
	for(;;) alt {
	g := <-tick =>
		if(g != timergen || busy)
			break;
		timerpid = 0;
		duearmed = 0;
		busy = 1;
		spawn worker(done);
	e := <-done =>
		busy = 0;
		for(; waiting != nil; waiting = tl waiting){
			# the reply channels are buffered: these never block
			if(e != nil)
				hd waiting <-= (0, e);
			else
				hd waiting <-= (len "sync", nil);
		}
		if(e == nil){
			nfail = 0;
			duearmed = 0;
			if(every > 0)
				setdue(sys->millisec() + every*1000);
		}else{
			nfail++;
			duearmed = 0;
			if(every > 0 || every == Boot && synced == 0){
				d := Retry0;
				for(i := 1; i < nfail && d < Retrymax; i++)
					d *= 2;
				if(d > Retrymax || kod)
					d = Retrymax;	# RATE, DENY: not again soon
				if(every > 0 && d > every)
					d = every;
				setdue(sys->millisec() + d*1000);
			}
		}
		arm(tick);
	(off, n, nil, rc) := <-fio.read =>
		if(rc == nil)
			break;
		b := array of byte status(busy);
		if(off > len b)
			off = len b;
		if(off+n > len b)
			n = len b - off;
		rc <-= (b[off:off+n], nil);
	(nil, data, nil, wc) := <-fio.write =>
		if(wc == nil)
			break;
		(nf, f) := sys->tokenize(string data, " \t\n");
		if(nf == 0){
			wc <-= (0, "empty command");
			break;
		}
		e: string;
		case hd f {
		"sync" =>
			waiting = wc :: waiting;
			if(!busy){
				busy = 1;
				duearmed = 0;
				arm(tick);
				spawn worker(done);
			}
			continue;
		"every" =>
			if(nf != 2){
				e = "usage: every <n>[smhd]|boot|off";
				break;
			}
			n: int;
			(n, e) = parseevery(hd tl f);
			if(e != nil)
				break;
			every = n;
			duearmed = 0;
			if(every > 0){
				if(synced == 0)
					setdue(sys->millisec());
				else
					setdue(syncms + every*1000);
			}else if(every == Boot && synced == 0)
				setdue(sys->millisec());
			if(!busy)
				arm(tick);
			sys->print("timesync: every %s\n", fmtevery(every));
		"server" =>
			if(nf != 2)
				e = "usage: server <name>";
			else
				server = hd tl f;
		* =>
			e = "unknown command: "+hd f;
		}
		if(e != nil)
			wc <-= (0, e);
		else
			wc <-= (len data, nil);
	}
}

worker(done: chan of string)
{
	e: string;
	{
		e = sync();
	}exception x{
	"*" =>
		e = "exception: "+x;
	}
	done <-= e;
}

setdue(ms: int)
{
	due = ms;
	duearmed = 1;
}

# the timer: a process asleep until `due'; a new arm() replaces it
arm(tick: chan of int)
{
	if(timerpid != 0)
		kill(timerpid);
	timerpid = 0;
	timergen++;
	if(!duearmed)
		return;
	ms := due - sys->millisec();
	if(ms < 0)
		ms = 0;
	pidc := chan of int;
	spawn timer(ms, timergen, tick, pidc);
	timerpid = <-pidc;
}

timer(ms, gen: int, tick: chan of int, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	if(ms > 0)
		sys->sleep(ms);
	tick <-= gen;
}

status(busy: int): string
{
	# by the wall clock: with every=boot it can pass the 24.8 days of an int
	ago := -1;
	if(synced != 0 && (ago = now() - synced) < 0)
		ago = 0;	# the clock was set back by hand
	next := -1;
	if(duearmed){
		next = (due - sys->millisec())/1000;
		if(next < 0)
			next = 0;
	}
	s := sys->sprint("server %s\nevery %s\nsynced %d\nago %d\nnext %d\n",
		server, fmtevery(every), synced, ago, next);
	if(synced != 0)
		s += sys->sprint("stratum %d\nrtt %d\nstep %d\n", stratum, rtt, step);
	s += sys->sprint("busy %d\n", busy);
	if(lasterr != "")
		s += "error "+lasterr+"\n";
	return s;
}

#
# One sync: ask, check, set /dev/time and /dev/rtc.
#

sync(): string
{
	kod = 0;
	(a, e) := ask(server);
	if(e == nil)
		e = setclock(a);
	if(e != nil){
		lasterr = e;
		sys->print("timesync: %s\n", e);
		return e;
	}
	lasterr = "";
	return nil;
}

ask(srv: string): (ref Ans, string)
{
	c := dial->dial(dial->netmkaddr(srv, "udp", "123"), nil);
	if(c == nil)
		return (nil, sys->sprint("cannot dial %s: %r", srv));
	replies := chan of array of byte;
	pidc := chan of int;
	spawn reader(c.dfd, replies, pidc);
	rpid := <-pidc;

	a: ref Ans;
	e := "no answer from "+srv;
	for(i := 0; i < Tries && a == nil; i++){
		req := array[48] of {* => byte 0};
		req[0] = byte 16r23;	# LI 0, version 4, client
		# our transmit time; the server copies it into the answer's
		# originate field, which tells our answer from a stale one
		t1 := sys->millisec();
		put64(req, 40, (big now() + Ntpepoch)<<32 | big (i+1));
		if(sys->write(c.dfd, req, len req) != len req){
			e = sys->sprint("write to %s: %r", srv);
			continue;
		}
		tmo := chan[1] of int;
		spawn alarm(tmo, Wait);
		(a, e) = answer(replies, tmo, req[40:48], t1, srv);
		if(a == nil && len e > 2 && e[0:2] == "!!"){	# not worth another try
			e = e[2:];
			break;
		}
	}
	kill(rpid);
	if(a == nil){
		if(len e > 2 && e[0:2] == "!!")
			e = e[2:];
		return (nil, e);
	}
	return (a, nil);
}

# the first answer that is ours before the alarm; an error that starts
# with "!!" means the server said no
answer(replies: chan of array of byte, tmo: chan of int, org: array of byte, t1: int, srv: string): (ref Ans, string)
{
	for(;;) alt {
	b := <-replies =>
		t4 := sys->millisec();
		if(b == nil)
			return (nil, sys->sprint("read from %s: %r", srv));
		if(len b < 48 || (int b[0] & 7) != 4 || !eqbytes(b[24:32], org)){
			if(debug)
				sys->fprint(stderr, "timesync: dropped a reply (%d bytes)\n", len b);
			continue;
		}
		li := int b[0] >> 6;
		st := int b[1];
		if(st == 0){
			kod = 1;
			return (nil, "!!"+srv+" said "+kodcode(b[12:16]));
		}
		if(li == 3 || st > 15)
			return (nil, "!!"+srv+" is not synchronised");
		secs := get32(b, 40);
		if(secs < big 16r80000000)
			secs += big 1<<32;	# NTP era 1, after 2036
		frac := get32(b, 44);
		r := t4 - t1;
		us := (secs - Ntpepoch)*big 1000000 + ((frac*big 1000000) >> 32) + big (r/2)*big 1000;
		if(us/big 1000000 < big Floor)
			return (nil, "!!"+srv+" answered a time before 2025");
		if(debug)
			sys->fprint(stderr, "timesync: %s stratum %d rtt %d ms t %bd\n", srv, st, r, us);
		return (ref Ans(us, r, st), nil);
	<-tmo =>
		return (nil, "no answer from "+srv);
	}
}

reader(fd: ref Sys->FD, replies: chan of array of byte, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	buf := array[512] of byte;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0){
			replies <-= nil;
			return;
		}
		b := array[n] of byte;
		b[0:] = buf[0:n];
		replies <-= b;
	}
}

alarm(tmo: chan of int, ms: int)
{
	sys->sleep(ms);
	tmo <-= 1;
}

setclock(a: ref Ans): string
{
	old := readbig("/dev/time");
	fd := sys->open("/dev/time", Sys->OWRITE);
	if(fd == nil || sys->fprint(fd, "%bd", a.t) < 0)
		return sys->sprint("cannot set /dev/time: %r");
	t := int (a.t / big 1000000);
	step = 0;
	if(old > big 0)
		step = int ((a.t - old) / big 1000000);
	synced = t;
	syncms = sys->millisec();
	rtt = a.rtt;
	stratum = a.stratum;

	tm := daytime->gmt(t);
	when := sys->sprint("%.4d-%.2d-%.2d %.2d:%.2d:%.2d",
		tm.year+1900, tm.mon+1, tm.mday, tm.hour, tm.min, tm.sec);
	rtc := "";
	if((fd = sys->open("/dev/rtc", Sys->OWRITE)) != nil && sys->fprint(fd, "%s", when) < 0)
		rtc = sys->sprint("; /dev/rtc: %r");
	sign := "+";
	if(step < 0)
		sign = "";
	sys->print("timesync: %s UTC from %s (stratum %d, %d ms, step %s%d s)%s\n",
		when, server, stratum, rtt, sign, step, rtc);
	return nil;
}

#
# Little helpers
#

parseevery(s: string): (int, string)
{
	case s {
	"off" or "never" =>
		return (Off, nil);
	"boot" or "start" =>
		return (Boot, nil);
	}
	if(s == "")
		return (0, "empty period");
	m := 1;
	n := s[0:len s-1];
	case s[len s-1] {
	's' =>	m = 1;
	'm' =>	m = 60;
	'h' =>	m = 3600;
	'd' =>	m = 86400;
	* =>	n = s;
	}
	if(n == "" || !digits(n))
		return (0, "bad period "+s+" (use 30m, 6h, 1d, boot or off)");
	if(big n * big m > big Maxevery)
		return (0, sys->sprint("period %s is over %dd", s, Maxevery/86400));
	v := int n * m;
	if(v < Minevery)
		return (0, sys->sprint("period %s is under %dm", s, Minevery/60));
	return (v, nil);
}

fmtevery(n: int): string
{
	if(n == Off)
		return "off";
	if(n == Boot)
		return "boot";
	if(n % 86400 == 0)
		return string (n/86400)+"d";
	if(n % 3600 == 0)
		return string (n/3600)+"h";
	if(n % 60 == 0)
		return string (n/60)+"m";
	return string n+"s";
}

digits(s: string): int
{
	for(i := 0; i < len s; i++)
		if(s[i] < '0' || s[i] > '9')
			return 0;
	return 1;
}

# kiss-o'-death code (RATE, DENY...), RFC 4330 section 8
kodcode(b: array of byte): string
{
	s := "";
	for(i := 0; i < len b && b[i] != byte 0; i++)
		if(int b[i] >= ' ' && int b[i] < 16r7f)
			s[len s] = int b[i];
	if(s == "")
		return "no (stratum 0)";
	return s;
}

now(): int
{
	t := readbig("/dev/time");
	if(t <= big 0)
		return 0;
	return int (t / big 1000000);
}

readbig(f: string): big
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return big -1;
	b := array[64] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return big -1;
	return big string b[0:n];
}

get32(a: array of byte, o: int): big
{
	return (big a[o]<<24) | (big a[o+1]<<16) | (big a[o+2]<<8) | big a[o+3];
}

put64(a: array of byte, o: int, v: big)
{
	for(i := 7; i >= 0; i--){
		a[o+i] = byte v;
		v >>= 8;
	}
}

eqbytes(a, b: array of byte): int
{
	if(len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

kill(pid: int)
{
	fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}
