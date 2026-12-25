implement Services;

#
# Background services installed as packages (module/services.m,
# apps/README.md): what they are, what the user set, start and stop.
#
# Like cmd/app.b this reads the packages itself, without lib/sysupdate
# (which brings https and keyring with it): it is loaded at boot.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "readdir.m";
	readdir: Readdir;
include "bufio.m";
	bufio: Bufio;
include "json.m";
	json: JSON;
	JValue: import json;
include "regex.m";
	regex: Regex;
include "sysset.m";
	ss: Sysset;
include "services.m";

Command: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

DIRS: con "/n/sd/apps /data/apps";	# the card first, as lib/sysupdate

# a service that fails is started again after 5, 10, 20, 40 and 80 s, and
# then given up; one that ran for STEADY starts the count anew
TRIES: con 5;
FIRSTWAIT: con 5;		# s
STEADY: con 10*60*1000;	# ms

init(): string
{
	sys = load Sys Sys->PATH;
	readdir = load Readdir Readdir->PATH;
	if(readdir == nil)
		return sys->sprint("cannot load %s: %r", Readdir->PATH);
	bufio = load Bufio Bufio->PATH;
	json = load JSON JSON->PATH;
	if(bufio == nil || json == nil)
		return sys->sprint("cannot load %s: %r", JSON->PATH);
	json->init(bufio);
	ss = load Sysset Sysset->PATH;
	if(ss == nil)
		return sys->sprint("cannot load %s: %r", Sysset->PATH);
	ss->init();
	return nil;
}

installing(s: string): int
{
	for(i := 0; i < len s; i++)
		if(s[i] == '.')
			return 1;
	return 0;
}

all(): array of ref Service
{
	l: list of ref Service;
	(nil, dirs) := sys->tokenize(DIRS, " ");
	for(; dirs != nil; dirs = tl dirs){
		(d, n) := readdir->init(hd dirs, Readdir->NAME);
		for(i := 0; i < n; i++){
			# a `.': a version being installed (module/appswap.m)
			if((d[i].mode & Sys->DMDIR) == 0 || inlist(d[i].name, l) || installing(d[i].name))
				continue;
			if((s := readsvc(hd dirs, d[i].name)) != nil)
				l = s :: l;
		}
	}
	a := array[len l] of ref Service;
	for(i := len a - 1; l != nil; l = tl l)
		a[i--] = hd l;
	# a few: insertion sort by title
	for(i = 1; i < len a; i++)
		for(j := i; j > 0 && a[j].title < a[j-1].title; j--)
			(a[j], a[j-1]) = (a[j-1], a[j]);
	return a;
}

inlist(name: string, l: list of ref Service): int
{
	for(; l != nil; l = tl l)
		if((hd l).name == name)
			return 1;
	return 0;
}

lookup(name: string): ref Service
{
	if(!goodname(name))
		return nil;
	(nil, dirs) := sys->tokenize(DIRS, " ");
	for(; dirs != nil; dirs = tl dirs)
		if((s := readsvc(hd dirs, name)) != nil)
			return s;
	return nil;
}

readsvc(top, name: string): ref Service
{
	dir := top+"/"+name;
	sv := readfile(dir+"/service.json");
	if(sv == nil)
		return nil;
	(j, nil) := json->readjson(bufio->sopen(sv));
	if(j == nil || !j.isobject())
		return nil;
	s := ref Service;
	s.name = name;
	s.title = name;
	s.dir = dir;
	s.start = "manual";
	(nil, lines) := sys->tokenize(readfile(dir+"/app"), "\n");
	for(; lines != nil; lines = tl lines){
		(k, v) := split(hd lines);
		case k {
		"title" =>	s.title = v;
		"desc" =>	s.desc = v;
		"version" =>	s.version = v;
		}
	}
	s.run = jstr(j, "run");
	if(jstr(j, "start") == "auto")
		s.start = "auto";
	s.after = jstr(j, "after");
	s.status = jstr(j, "status");
	fl: list of ref Field;
	fj := j.get("fields");
	if(fj != nil)
		pick a := fj {
		Array =>
			for(i := 0; i < len a.a; i++){
				o := a.a[i];
				if(o == nil || !o.isobject())
					continue;
				f := ref Field;
				f.label = jstr(o, "name");
				f.key = keyof(f.label);
				if((l := jstr(o, "label")) != nil)
					f.label = l;
				f.kind = jstr(o, "type");
				if(f.kind == nil)
					f.kind = "string";
				f.regex = jstr(o, "regex");
				f.secret = jtrue(o, "secret");
				f.required = jtrue(o, "required");
				if(f.key != nil && f.key != "start" && f.key != "service")
					fl = f :: fl;
			}
		}
	for(; fl != nil; fl = tl fl)
		s.fields = hd fl :: s.fields;
	if(s.run == nil)
		return nil;
	return s;
}

jstr(j: ref JValue, k: string): string
{
	v := j.get(k);
	if(v == nil)
		return nil;
	pick x := v {
	String =>
		return x.s;
	}
	return nil;
}

jtrue(j: ref JValue, k: string): int
{
	v := j.get(k);
	return v != nil && v.istrue();
}

# "Tunnel Token" -> "tunnel_token": the attribute in /data/config
keyof(name: string): string
{
	k := "";
	for(i := 0; i < len name && len k < 32; i++){
		c := name[i];
		if(c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
		if(c == ' ')
			c = '_';
		if(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_')
			k[len k] = c;
	}
	return k;
}

#
# what the user set: the entry service=<name> of /data/config
#

conf(name: string): list of (string, string)
{
	for(el := ss->entries("service"); el != nil; el = tl el){
		e := hd el;
		if(e != nil && (hd e).t0 == "service" && (hd e).t1 == name)
			return tl e;
	}
	return nil;
}

get(name, key: string): string
{
	if(!goodname(name))
		return nil;
	for(l := conf(name); l != nil; l = tl l)
		if((hd l).t0 == key)
			return (hd l).t1;
	return nil;
}

set(name, key, value: string): string
{
	if(!goodname(name) || !goodname(key) || key == "service")
		return "bad name";
	for(i := 0; i < len value; i++)
		if(value[i] == '\n' || value[i] == '\r')
			return "one line only";
	pl: list of (string, string);
	for(l := conf(name); l != nil; l = tl l)
		if((hd l).t0 != key)
			pl = hd l :: pl;
	if(value != nil)
		pl = (key, value) :: pl;
	out: list of (string, string);
	for(; pl != nil; pl = tl pl)
		out = hd pl :: out;
	return ss->setentry("service", name, out);
}

check(f: ref Field, value: string): string
{
	if(f == nil || value == nil || f.regex == nil)
		return nil;
	if(regex == nil)
		regex = load Regex Regex->PATH;
	if(regex == nil)
		return nil;
	(re, e) := regex->compile(f.regex, 0);
	if(e != nil)
		return nil;	# the package's mistake, not the user's
	if(regex->execute(re, value) == nil)
		return f.label+": not valid";
	return nil;
}

missing(s: ref Service): ref Field
{
	for(f := s.fields; f != nil; f = tl f)
		if((hd f).required && get(s.name, (hd f).key) == nil)
			return hd f;
	return nil;
}

auto(s: ref Service): int
{
	v := get(s.name, "start");
	if(v == nil)
		v = s.start;
	return v == "auto";
}

setauto(s: ref Service, on: int): string
{
	v := "manual";
	if(on)
		v = "auto";
	return set(s.name, "start", v);
}

#
# running
#

# /tmp/svc/<name>: the service's process group, its keeper's (0: none)
# and, when it failed, what happened
runfile(name: string): (int, int, string)
{
	if(!goodname(name))
		return (0, 0, nil);
	(n, l) := sys->tokenize(readfile(RUNDIR+"/"+name), "\n");
	if(n < 1)
		return (0, 0, nil);
	pid := int hd l;
	l = tl l;
	if(l == nil)
		return (pid, 0, nil);
	if(tl l == nil)
		return (pid, int hd l, nil);
	return (pid, int hd l, hd tl l);
}

record(name: string, pid, keeper: int, why: string): string
{
	mkdir(RUNDIR);
	fd := sys->create(RUNDIR+"/"+name, Sys->OWRITE, 8r644);
	if(fd == nil || sys->fprint(fd, "%d\n%d\n%s\n", pid, keeper, why) < 0)
		return sys->sprint("cannot write %s/%s: %r", RUNDIR, name);
	return nil;
}

alive(pid: int): int
{
	if(pid <= 0)
		return 0;
	(ok, nil) := sys->stat("/prog/"+string pid+"/status");
	return ok >= 0;
}

state(name: string): string
{
	(pid, keeper, why) := runfile(name);
	if(alive(pid))
		return "running";
	if(alive(keeper))
		return "waiting";
	if(why != nil)
		return "failed";
	return "stopped";
}

# one that waits to be started again counts: it can be stopped
running(name: string): int
{
	(pid, keeper, nil) := runfile(name);
	return alive(pid) || alive(keeper);
}

# the run line with the fields in: a word that is $name becomes the
# value; [a group] goes when a field in it is empty
argv(s: ref Service): list of string
{
	(nil, w) := sys->tokenize(s.run, " \t");
	out, grp: list of string;
	ingrp := 0;
	drop := 0;
	for(; w != nil; w = tl w){
		x := hd w;
		if(!ingrp && x[0] == '['){
			ingrp = 1;
			drop = 0;
			grp = nil;
			x = x[1:];
		}
		close := 0;
		if(ingrp && x != nil && x[len x-1] == ']'){
			close = 1;
			x = x[0:len x-1];
		}
		if(x != nil){
			if(x[0] == '$'){
				x = get(s.name, x[1:]);
				if(x == nil)
					drop = 1;
			}
			if(x != nil){
				if(ingrp)
					grp = x :: grp;
				else
					out = x :: out;
			}
		}
		if(close){
			if(!drop)
				for(grp = rev(grp); grp != nil; grp = tl grp)
					out = hd grp :: out;
			ingrp = 0;
		}
	}
	return rev(out);
}

start(s: ref Service): string
{
	if(s == nil)
		return "no such service";
	if(running(s.name))
		return nil;
	if(!restarts(s)){
		(nil, e) := start1(s, 0, nil);
		return e;
	}
	r := chan of string;
	spawn keep(s, r);
	return <-r;
}

# "restart" of service.json, which only start needs
restarts(s: ref Service): int
{
	(j, nil) := json->readjson(bufio->sopen(readfile(s.dir+"/service.json")));
	return j != nil && j.isobject() && jstr(j, "restart") == "failure";
}

# start it once; keeper is the process that waits for its end, or 0, and
# why is where a failure is told to it
start1(s: ref Service, keeper: int, why: chan of string): (int, string)
{
	if((m := missing(s)) != nil)
		return (0, m.label+" is not set");
	av := argv(s);
	if(av == nil)
		return (0, "nothing to run");
	path := hd av;
	if(len path < 4 || path[len path-4:] != ".dis")
		path += ".dis";
	if(path[0] != '/')
		path = "/dis/"+path;
	pidc := chan of int;
	r := chan of string;
	spawn startproc(s.dir, path, av, why, pidc, r);
	pid := <-pidc;
	# before it runs, for stop to find it
	e := record(s.name, pid, keeper, nil);
	r <-= e;
	if(e == nil)
		e = <-r;
	if(e != nil)
		sys->remove(RUNDIR+"/"+s.name);
	return (pid, e);
}

# a group and a namespace of its own, with the package's dis/ after the
# system's /dis and its folder as the current directory (as cmd/app.b)
startproc(dir, path: string, av: list of string, why: chan of string, pidc: chan of int, r: chan of string)
{
	# only the standard descriptors: see runproc in sysupdate.b
	pid := sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->NEWFD|Sys->FORKENV, 0 :: 1 :: 2 :: nil);
	pidc <-= pid;
	if(<-r != nil)
		return;
	bindtree(dir+"/dis", "/dis");
	sys->chdir(dir);
	c := load Command path;
	if(c == nil){
		r <-= sys->sprint("cannot load %s: %r", path);
		return;
	}
	r <-= nil;
	{
		c->init(nil, av);
	}exception e{
	"*" =>
		sys->fprint(sys->fildes(2), "service: %s: %s\n", hd av, e);
		if(why != nil){
			if(len e > 5 && e[0:5] == "fail:")
				e = e[5:];
			if(e == nil)
				e = "failed";
			why <-= e;
			# what it left behind, before it is started again: the
			# group but this process, which hears of each one that
			# is killed if it asked to (exceptions notifyleader)
			{
				killgrp(pid);
			}exception{
			"*" =>
				;
			}
		}
	}
}

#
# The keeper of a service with "restart": "failure": a process that reads
# its own /prog/n/wait, so it uses no CPU while the service runs.  An init
# that returns has finished, and one that is killed was stopped by
# somebody: neither is started again.
#
keep(s: ref Service, r: chan of string)
{
	me := sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->NEWFD|Sys->FORKENV, 0 :: 1 :: 2 :: nil);
	wfd := sys->open("/prog/"+string me+"/wait", Sys->OREAD);
	if(wfd == nil){
		r <-= sys->sprint("cannot wait for %s: %r", s.name);
		return;
	}
	why := chan[1] of string;
	t := sys->millisec();
	(pid, e) := start1(s, me, why);
	r <-= e;
	if(e != nil)
		return;
	name := s.name;
	for(n := 0;; n++){
		if(e == nil){
			how := ending(wfd, pid);
			alt{
			e = <-why =>
				;
			* =>
				if(how == "killed")
					log(name+": killed, not started again");
				return;
			}
			ran := sys->millisec() - t;
			if(ran < 0 || ran >= STEADY)
				n = 0;
		}
		if(n >= TRIES){
			log(sys->sprint("%s: %s: given up after starting it again %d times", name, e, TRIES));
			record(name, 0, 0, sys->sprint("given up: %s", e));
			return;
		}
		wait := FIRSTWAIT << n;
		log(sys->sprint("%s: %s: again in %d s (%d of %d)", name, e, wait, n+1, TRIES));
		record(name, 0, me, sys->sprint("failed: %s; again in %d s", e, wait));
		sys->sleep(wait*1000);
		{
			if(s.after == "net")
				waitnet();
			t = sys->millisec();
			# the package and its settings as they are now
			if((s = lookup(name)) == nil){
				log(name+": not installed any more");
				sys->remove(RUNDIR+"/"+name);
				return;
			}
			(pid, e) = start1(s, me, why);
		}exception x{
		"*" =>	# no memory, say
			e = x;
		}
	}
}

# wait for the end of pid.  /prog/n/wait has a line for each process this
# one started: 12 "Module":what it ended with, nothing or "killed"
ending(wfd: ref Sys->FD, pid: int): string
{
	buf := array[512] of byte;
	while((n := sys->read(wfd, buf, len buf)) > 0){
		m := string buf[0:n];
		if(int m == pid){
			for(i := len m; i > 0 && m[i-1] != ':'; i--)
				;
			return m[i:];
		}
	}
	return nil;
}

# on the kernel's console: the window it was started from may be gone
log(s: string)
{
	fd := sys->open("#c/cons", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "service: %s\n", s);
}

bindtree(src, dst: string)
{
	if(sys->bind(src, dst, Sys->MAFTER) < 0)
		return;
	(d, n) := readdir->init(src, Readdir->NONE);
	for(i := 0; i < n; i++)
		if(d[i].mode & Sys->DMDIR){
			(ok, st) := sys->stat(dst+"/"+d[i].name);
			if(ok >= 0 && st.mode & Sys->DMDIR &&
			   (st.qid.path != d[i].qid.path || st.dtype != d[i].dtype || st.dev != d[i].dev))
				bindtree(src+"/"+d[i].name, dst+"/"+d[i].name);
		}
}

killgrp(pid: int): int
{
	fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
	if(fd == nil)
		return -1;
	return sys->fprint(fd, "killgrp");
}

stop(name: string): string
{
	(pid, keeper, nil) := runfile(name);
	if(alive(keeper)){
		if(killgrp(keeper) < 0 && alive(keeper))
			return sys->sprint("cannot stop %s: %r", name);
		# it may be starting the service right now: once it is gone,
		# the file says which one is there to stop
		for(i := 0; alive(keeper) && i < 40; i++)
			sys->sleep(50);
		(pid, nil, nil) = runfile(name);
	}
	if(alive(pid) && killgrp(pid) < 0 && alive(pid))
		return sys->sprint("cannot stop %s: %r", name);
	if(goodname(name))
		sys->remove(RUNDIR+"/"+name);
	return nil;
}

status(s: ref Service): list of string
{
	if(s == nil)
		return nil;
	(pid, nil, why) := runfile(s.name);
	if(!alive(pid)){
		if(why != nil)
			return why :: nil;
		return nil;
	}
	if(s.status == nil)
		return nil;
	l: list of string;
	(nil, lines) := sys->tokenize(readfile(s.status), "\n");
	for(; lines != nil; lines = tl lines){
		(k, nil) := split(hd lines);
		if(k != "pid")
			l = hd lines :: l;
	}
	return rev(l);
}

#
# boot
#

boot()
{
	now, later: list of ref Service;
	a := all();
	for(i := 0; i < len a; i++)
		if(auto(a[i])){
			if(a[i].after == "net")
				later = a[i] :: later;
			else
				now = a[i] :: now;
		}
	for(; now != nil; now = tl now)
		boot1(hd now);
	if(later != nil)
		spawn netboot(later);
}

boot1(s: ref Service)
{
	e := start(s);
	if(e != nil)
		sys->print("service: %s: %s\n", s.name, e);
	else
		sys->print("service: %s started\n", s.name);
}

netboot(l: list of ref Service)
{
	sys->pctl(Sys->NEWPGRP, nil);
	waitnet();
	for(; l != nil; l = tl l)
		boot1(hd l);
}

# the Wi-Fi joins and gets its address some time after the boot; look
# every 5 s for the first two minutes, then every 30 s
waitnet()
{
	for(n := 0; !hasaddr(); n++){
		if(n < 24)
			sys->sleep(5*1000);
		else
			sys->sleep(30*1000);
	}
}

# an interface other than the loopback has an address
hasaddr(): int
{
	(d, n) := readdir->init("/net/ipifc", Readdir->NONE);
	for(i := 0; i < n; i++){
		if((d[i].mode & Sys->DMDIR) == 0)
			continue;
		(nil, f) := sys->tokenize(readfile("/net/ipifc/"+d[i].name+"/local"), " \t\n");
		for(; f != nil; f = tl f){
			a := hd f;
			if(a != nil && a[0] >= '1' && a[0] <= '9' && !(len a > 4 && a[0:4] == "127.") && dotted(a))
				return 1;
		}
	}
	return 0;
}

dotted(s: string): int
{
	n := 0;
	for(i := 0; i < len s; i++){
		if(s[i] == '.')
			n++;
		else if(s[i] < '0' || s[i] > '9')
			return 0;
	}
	return n == 3;
}

#
# little helpers
#

goodname(s: string): int
{
	if(s == nil || len s > 32)
		return 0;
	for(i := 0; i < len s; i++){
		c := s[i];
		if(!(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_'))
			return 0;
	}
	return 1;
}

split(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == ' ' || s[i] == '\t'){
			for(j := i; j < len s && (s[j] == ' ' || s[j] == '\t'); j++)
				;
			return (s[0:i], s[j:]);
		}
	return (s, "");
}

rev(l: list of string): list of string
{
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

mkdir(d: string)
{
	(ok, nil) := sys->stat(d);
	if(ok < 0)
		sys->create(d, Sys->OREAD, Sys->DMDIR|8r755);
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	s := "";
	buf := array[2048] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		s += string buf[0:n];
	return s;
}
