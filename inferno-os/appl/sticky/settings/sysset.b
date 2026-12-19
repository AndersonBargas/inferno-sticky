implement Sysset;

#
# The settings programs only read and write files; this module knows
# which ones.  The live state is in the kernel's ctl files; what survives
# a restart is in /data/config, an attrdb(6) file that apply() writes to
# those ctl files at boot (sysinit).  The kernel reads no settings.
# See module/sysset.m and docs/settings.md.
#

include "sys.m";
	sys: Sys;

include "bufio.m";

include "attrdb.m";
	attrdb: Attrdb;
	Db, Tuples, Attr: import attrdb;

include "sysset.m";

init()
{
	sys = load Sys Sys->PATH;
	if(attrdb == nil){
		attrdb = load Attrdb Attrdb->PATH;
		if(attrdb != nil && attrdb->init() != nil)
			attrdb = nil;
	}
}

#
# /data/config
#

# the first value of attr, nil if the file or the attribute is missing
get(attr: string): string
{
	for(l := entries(attr); l != nil; l = tl l)
		for(p := hd l; p != nil; p = tl p)
			if((hd p).t0 == attr)
				return (hd p).t1;
	return nil;
}

# every entry of /data/config (all its lines) that has attr, in file order
entries(attr: string): list of list of (string, string)
{
	return dbentries(Config, attr);
}

dbentries(file, attr: string): list of list of (string, string)
{
	if(attrdb == nil)
		return nil;
	db := Db.open(file);
	if(db == nil)
		return nil;
	r: list of list of (string, string);
	ptr: ref Attrdb->Dbptr;
	for(;;){
		e: ref Attrdb->Dbentry;
		(e, ptr) = db.find(ptr, attr);
		if(e == nil)
			break;
		pl: list of (string, string);
		for(ll := e.lines; ll != nil; ll = tl ll)
			for(al := (hd ll).pairs; al != nil; al = tl al)
				pl = ((hd al).attr, (hd al).val) :: pl;
		r = revpairs(pl) :: r;
	}
	rl: list of list of (string, string);
	for(; r != nil; r = tl r)
		rl = hd r :: rl;
	return rl;
}

# attr=val on the line that has attr now (the other pairs of that line
# stay), or a new line at the end; val nil drops the pair
set(attr, val: string): string
{
	return rewrite(attr, nil, (attr, val) :: nil, 0);
}

# the entry whose first pair is key=kval becomes key=kval pairs...;
# pairs nil removes it
setentry(key, kval: string, pairs: list of (string, string)): string
{
	if(pairs == nil)
		return rewrite(key, kval, nil, 1);
	return rewrite(key, kval, (key, kval) :: pairs, 1);
}

rewrite(key, kval: string, pairs: list of (string, string), whole: int): string
{
	if(attrdb == nil)
		return "cannot load "+Attrdb->PATH;
	text := readall(Config);
	if(text == nil)
		text = Header;
	out := "";
	done := 0;
	skip := 0;	# the continuation lines of a replaced entry
	for(lines := splitlines(text); lines != nil; lines = tl lines){
		line := hd lines;
		cont := line != nil && (line[0] == ' ' || line[0] == '\t');
		if(skip && cont)
			continue;
		skip = 0;
		if(done){
			out += line+"\n";
			continue;
		}
		(t, nil) := attrdb->parseline(line, 0);
		if(t == nil || t.pairs == nil){
			out += line+"\n";
			continue;
		}
		if(whole){
			a := hd t.pairs;
			if(cont || a.attr != key || a.val != kval){
				out += line+"\n";
				continue;
			}
			if(pairs != nil)
				out += fmtpairs(pairs)+"\n";
			done = skip = 1;
			continue;
		}
		if(!t.hasattr(key)){
			out += line+"\n";
			continue;
		}
		# replace key's pair in this line, keep the others
		(nil, val) := hd pairs;
		pl: list of (string, string);
		for(al := t.pairs; al != nil; al = tl al){
			if((hd al).attr == key){
				if(val != nil && !done)
					pl = (key, val) :: pl;
				done = 1;
			}else
				pl = ((hd al).attr, (hd al).val) :: pl;
		}
		pl = revpairs(pl);
		indent := "";
		if(cont)
			indent = "\t";
		if(pl != nil)
			out += indent+fmtpairs(pl)+"\n";
	}
	if(!done && pairs != nil){
		if(!whole && (hd pairs).t1 == nil)
			return nil;
		out += fmtpairs(pairs)+"\n";
	}
	return writeall(Config, out, 8r664);
}

attrline(l: list of (string, string)): string
{
	return fmtpairs(l);
}

fmtpairs(l: list of (string, string)): string
{
	s := "";
	for(; l != nil; l = tl l){
		(a, v) := hd l;
		if(s != "")
			s += " ";
		s += a;
		if(v != nil)
			s += "="+quote(v);
	}
	return s;
}

# attrdb quoting: '...' with '' for a quote, when the value needs it
quote(v: string): string
{
	plain := v != "";
	for(i := 0; i < len v; i++){
		c := v[i];
		if(!(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' ||
		   c == '.' || c == '_' || c == '-' || c == '/' || c == ':' || c == '+' || c == ',' ||
		   c >= 16r80)){
			plain = 0;
			break;
		}
	}
	if(plain)
		return v;
	q := "'";
	for(i = 0; i < len v; i++){
		if(v[i] == '\'')
			q += "'";
		q[len q] = v[i];
	}
	return q+"'";
}

revpairs(l: list of (string, string)): list of (string, string)
{
	r: list of (string, string);
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

splitlines(s: string): list of string
{
	l: list of string;
	start := 0;
	for(i := 0; i < len s; i++)
		if(s[i] == '\n'){
			l = s[start:i] :: l;
			start = i+1;
		}
	if(start < len s)
		l = s[start:] :: l;
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

readall(name: string): string
{
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil)
		return nil;
	s := "";
	buf := array[Sys->ATOMICIO] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		s += string buf[0:n];
	return s;
}

# the whole file, truncated first; mode for a new file
writeall(name, s: string, mode: int): string
{
	fd := sys->open(name, Sys->OWRITE|Sys->OTRUNC);
	if(fd == nil)
		fd = sys->create(name, Sys->OWRITE, mode);
	if(fd == nil)
		return sys->sprint("cannot write %s: %r", name);
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("cannot write %s: %r", name);
	return nil;
}

ctlwrite(name, msg: string): string
{
	fd := sys->open(name, Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("%s: %r", name);
	if(sys->fprint(fd, "%s", msg) < 0)
		return sys->sprint("%s: %s: %r", name, msg);
	return nil;
}

#
# Boot: /data/config to the ctl files (sysinit calls this before anyone
# opens /dev/draw).  Every setting is optional; a missing one keeps the
# kernel's default.  Returns the errors, one per line, or nil.
#
apply(): string
{
	errs := "";

	# energy: only after a normal start, so a profile that does not
	# hold on this unit cannot put it in a reset loop
	resetok := keyval(readfile("/dev/power"), "resetok") != "0";
	if((v := get("power")) != nil){
		if(resetok)
			errs += err(ctlwrite("/dev/power", "profile "+v));
		else
			sys->print("sysinit: last reset was not a normal one (%s); power=%s ignored\n",
				keyval(readfile("/dev/power"), "reset"), v);
	}
	if((v = get("cpu")) != nil && resetok)
		errs += err(ctlwrite("/dev/power", "cpu "+v));
	for(l := "autosleep" :: "sleepmode" :: "sleepio" :: "powerkey" :: nil; l != nil; l = tl l)
		if((v = get(hd l)) != nil)
			errs += err(ctlwrite("/dev/power", hd l+" "+v));

	# the screen: the scale goes before #i attaches the screen
	if((v = get("scale")) != nil && canscale())
		errs += err(ctlwrite("/dev/epdctl", "scale "+v));

	if((v = get("charge")) != nil)
		errs += err(ctlwrite("/dev/charge", v));
	if((v = get("sound")) != nil)
		errs += err(ctlwrite("/dev/buttonsctl", "sound "+v));
	if((v = get("uartlog")) != nil)
		errs += err(ctlwrite("/dev/logctl", "uart "+v));

	# the metric streams: stream=<name> period=<s> rec=on|off
	for(el := entries("stream"); el != nil; el = tl el){
		name, per, rec: string;
		for(p := hd el; p != nil; p = tl p)
			case (hd p).t0 {
			"stream" =>	if(name == nil) name = (hd p).t1;
			"period" =>	per = (hd p).t1;
			"rec" =>	rec = (hd p).t1;
			}
		if(name == nil)
			continue;
		if(per != nil)
			errs += err(ctlwrite(Streamsctl, name+" "+per));
		if(rec != nil)
			errs += err(ctlwrite(Streamsctl, "rec "+name+" "+rec));
	}

	# the time zone: Daytime reads /locale/timezone, which may hold the
	# path of a zone file.  Bound here, before wm forks the namespace,
	# so a later setzone reaches the windows already open.
	(tzok, nil) := sys->stat("/locale/timezone");
	if(tzok >= 0){
		errs += err(writeall(Tzfile, zone()+"\n", 8r664));
		if(sys->bind(Tzfile, "/locale/timezone", Sys->MREPL) < 0)
			errs += sys->sprint("bind %s: %r\n", Tzfile);
	}

	if(errs == "")
		return nil;
	return errs;
}

zone(): string
{
	z := get("timezone");
	if(z == nil)
		return "/locale/UTC";
	return z;
}

setzone(path: string): string
{
	(ok, nil) := sys->stat(path);
	if(ok < 0)
		return "no zone "+path;
	if((e := set("timezone", path)) != nil)
		return e;
	return writeall(Tzfile, path+"\n", 8r664);
}

err(e: string): string
{
	if(e == nil)
		return "";
	return e+"\n";
}

readfile(name: string): string
{
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

# a ctl file (create 0) or a whole file (create 1, truncated first)
writefile(name, s: string, create: int): string
{
	if(create)
		return writeall(name, s, 8r664);
	return ctlwrite(name, s);
}

# value of key=... in a line of space-separated key=value pairs
keyval(s, key: string): string
{
	(nil, l) := sys->tokenize(s, " \t\n");
	for(; l != nil; l = tl l){
		f := hd l;
		if(len f > len key && f[0:len key+1] == key+"=")
			return f[len key+1:];
	}
	return nil;
}

atoi(s: string): int
{
	n := 0;
	for(i := 0; i < len s && s[i] >= '0' && s[i] <= '9'; i++)
		n = n*10 + s[i]-'0';
	return n;
}

power(): ref Power
{
	s := readfile("/dev/power");
	if(s == nil)
		return nil;
	return ref Power(keyval(s, "profile"), atoi(keyval(s, "cpu")),
		atoi(keyval(s, "quiet")), atoi(keyval(s, "wake")),
		keyval(s, "reset"), atoi(keyval(s, "uptime"))/1000);
}

setpower(profile: string, persist: int): string
{
	e := writefile("/dev/power", profile, 0);
	if(e != nil)
		return e;
	if(persist)
		return set("power", profile);
	return nil;
}

# the profile the next boot applies, nil if none is saved
powersaved(): string
{
	return get("power");
}

profiledesc(profile: string): string
{
	case profile {
	"saver" =>
		return "80 MHz, fewer screen updates, longest battery";
	"balanced" =>
		return "160 MHz, the everyday setting";
	"performance" =>
		return "240 MHz, fastest, uses the most battery";
	}
	return "";
}

# the live scale, from the panel driver; a kernel without runtime scale
# has no /dev/epdctl and always runs at 2x
scale(): int
{
	s := readfile("/dev/epdctl");
	if(s == nil)
		return 2;
	(nil, l) := sys->tokenize(s, " \t\n");
	for(; l != nil && tl l != nil; l = tl l)
		if(hd l == "scale")
			return atoi(hd tl l);
	v := keyval(s, "scale");
	if(v != nil)
		return atoi(v);
	return 2;
}

canscale(): int
{
	(ok, nil) := sys->stat("/dev/epdctl");
	return ok >= 0;
}

scalesaved(): int
{
	s := get("scale");
	if(s == nil || s[0] < '1' || s[0] > '9')
		return -1;
	return atoi(s);
}

# save the scale for the next boot (no restart)
savescale(n: int): string
{
	if(n < 1 || n > 2)
		return "scale must be 1 or 2";
	return set("scale", string n);
}

# save the scale for the next boot and restart into it; only returns on
# error, and then the saved scale is back as it was
setscale(n: int): string
{
	if(n < 1 || n > 2)
		return "scale must be 1 or 2";
	if(!canscale())
		return "this system cannot change the scale (no /dev/epdctl)";
	old := get("scale");
	e := set("scale", string n);
	if(e != nil)
		return e;
	e = writefile("/dev/epdctl", "reboot", 0);
	set("scale", old);
	return "restart failed: "+e;
}

battery(): string
{
	s := readfile("/dev/battery");
	if(s == nil)
		return nil;
	pct := keyval(s, "percent");
	st := keyval(s, "status");
	if(pct == nil)
		return nil;
	if(st != nil)
		return pct+" "+st;
	return pct;
}

# the first word of a file, nil if there is none
firstword(name: string): string
{
	s := readfile(name);
	if(s == nil)
		return nil;
	(n, l) := sys->tokenize(s, " \t\r\n");
	if(n < 1)
		return nil;
	return hd l;
}

onoff(on: int): string
{
	if(on)
		return "on";
	return "off";
}

charge(): int
{
	case firstword("/dev/charge") {
	"on" =>	return 1;
	"off" =>	return 0;
	}
	return -1;
}

chargesaved(): int
{
	return get("charge") != "off";
}

setcharge(on, persist: int): string
{
	e := writefile("/dev/charge", onoff(on), 0);
	if(e != nil)
		return e;
	if(persist)
		return set("charge", onoff(on));
	return nil;
}

sound(): int
{
	s := readfile("/dev/buttonsinfo");
	if(s == nil)
		return -1;
	(nil, l) := sys->tokenize(s, " \t\n");
	for(; l != nil && tl l != nil; l = tl l)
		if(hd l == "sound")
			return hd tl l == "1";
	return -1;
}

soundsaved(): int
{
	return get("sound") == "on";
}

setsound(on, persist: int): string
{
	e := writefile("/dev/buttonsctl", "sound "+onoff(on), 0);
	if(e != nil)
		return e;
	if(persist)
		return set("sound", onoff(on));
	return nil;
}

beep(hz, ms: int): string
{
	return writefile("/dev/buzzer", sys->sprint("%d %d", hz, ms), 0);
}

uptime(secs: int): string
{
	if(secs < 60)
		return string secs+" s";
	m := secs/60;
	if(m < 60)
		return string m+" min";
	return sys->sprint("%d h %02d min", m/60, m%60);
}
