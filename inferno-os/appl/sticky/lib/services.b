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

pidof(name: string): int
{
	if(!goodname(name))
		return 0;
	p := int readfile(RUNDIR+"/"+name);
	if(p <= 0)
		return 0;
	(ok, nil) := sys->stat("/prog/"+string p+"/status");
	if(ok < 0)
		return 0;
	return p;
}

running(name: string): int
{
	return pidof(name) != 0;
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
	if((m := missing(s)) != nil)
		return m.label+" is not set";
	av := argv(s);
	if(av == nil)
		return "nothing to run";
	path := hd av;
	if(len path < 4 || path[len path-4:] != ".dis")
		path += ".dis";
	if(path[0] != '/')
		path = "/dis/"+path;
	r := chan of (int, string);
	spawn startproc(s.dir, path, av, r);
	(pid, e) := <-r;
	if(e != nil)
		return e;
	mkdir(RUNDIR);
	fd := sys->create(RUNDIR+"/"+s.name, Sys->OWRITE, 8r644);
	if(fd == nil)
		return sys->sprint("cannot write %s/%s: %r", RUNDIR, s.name);
	sys->fprint(fd, "%d\n", pid);
	return nil;
}

# a group and a namespace of its own, with the package's dis/ after the
# system's /dis and its folder as the current directory (as cmd/app.b)
startproc(dir, path: string, av: list of string, r: chan of (int, string))
{
	# only the standard descriptors: see runproc in sysupdate.b
	pid := sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->NEWFD|Sys->FORKENV, 0 :: 1 :: 2 :: nil);
	bindtree(dir+"/dis", "/dis");
	sys->chdir(dir);
	c := load Command path;
	if(c == nil){
		r <-= (0, sys->sprint("cannot load %s: %r", path));
		return;
	}
	r <-= (pid, nil);
	{
		c->init(nil, av);
	}exception e{
	"*" =>
		sys->fprint(sys->fildes(2), "service: %s: %s\n", hd av, e);
	}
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

stop(name: string): string
{
	p := pidof(name);
	if(p != 0){
		fd := sys->open("/prog/"+string p+"/ctl", Sys->OWRITE);
		if(fd == nil || sys->fprint(fd, "killgrp") < 0)
			return sys->sprint("cannot stop %s: %r", name);
	}
	if(goodname(name))
		sys->remove(RUNDIR+"/"+name);
	return nil;
}

status(s: ref Service): list of string
{
	if(s == nil || s.status == nil || !running(s.name))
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

# the Wi-Fi joins and gets its address some time after the boot; look
# every 5 s for the first two minutes, then every 30 s
netboot(l: list of ref Service)
{
	sys->pctl(Sys->NEWPGRP, nil);
	for(n := 0; !hasaddr(); n++){
		if(n < 24)
			sys->sleep(5*1000);
		else
			sys->sleep(30*1000);
	}
	for(; l != nil; l = tl l)
		boot1(hd l);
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
