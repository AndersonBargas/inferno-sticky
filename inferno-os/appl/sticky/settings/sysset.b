implement Sysset;

#
# The settings programs only read and write files; this module knows
# which ones.  See module/sysset.m and docs/power-profiles.md.
#

include "sys.m";
	sys: Sys;

include "sysset.m";

init()
{
	sys = load Sys Sys->PATH;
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

# /data is a log-structured FS whose writes do not truncate: a shorter
# text written over a longer one keeps the old tail ("profile saver\nnce\n").
# So a text for /data is padded with spaces before its final newline to the
# old length; the readers (the kernel's profload, the vt) ignore the blanks.
# /data/scale has no newline at all: the vt trims blanks but not '\n'.
writefile(name, s: string, create: int): string
{
	fd: ref Sys->FD;
	if(create){
		(ok, d) := sys->stat(name);
		if(ok >= 0 && int d.length > len array of byte s){
			pad := int d.length - len array of byte s;
			nl := len s > 0 && s[len s-1] == '\n';
			if(nl)
				s = s[0:len s-1];
			for(; pad > 0; pad--)
				s += " ";
			if(nl)
				s += "\n";
		}
		fd = sys->open(name, Sys->OWRITE|Sys->OTRUNC);
		if(fd == nil)
			fd = sys->create(name, Sys->OWRITE, 8r664);
	}else
		fd = sys->open(name, Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("%s: %r", name);
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("%s: %r", name);
	return nil;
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
		keyval(s, "saved"), atoi(keyval(s, "uptime"))/1000);
}

setpower(profile: string, persist: int): string
{
	e := writefile("/dev/power", profile, 0);
	if(e != nil)
		return e;
	if(persist)
		return writefile("/data/power", "profile "+profile+"\n", 1);
	return nil;
}

# the profile /data/power applies at boot (the last "profile" line or
# bare profile name), nil if there is none
powersaved(): string
{
	s := readfile("/data/power");
	if(s == nil)
		return nil;
	p: string;
	(nil, l) := sys->tokenize(s, "\n");
	for(; l != nil; l = tl l){
		(n, w) := sys->tokenize(hd l, " \t");
		if(n == 2 && hd w == "profile")
			p = hd tl w;
		else if(n == 1 && hd w != "" && (hd w)[0] != '#')
			p = hd w;
	}
	return p;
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
	s := readfile("/data/scale");
	if(s == nil || len s == 0 || s[0] < '1' || s[0] > '9')
		return -1;
	return atoi(s);
}

# save the scale for the next boot and restart into it; only returns on
# error, and then /data/scale is back as it was
setscale(n: int): string
{
	if(n < 1 || n > 2)
		return "scale must be 1 or 2";
	if(!canscale())
		return "this system cannot change the scale (no /dev/epdctl)";
	old := readfile("/data/scale");
	e := writefile("/data/scale", string n, 1);
	if(e != nil)
		return e;
	e = writefile("/dev/epdctl", "reboot", 0);
	if(old != nil)
		writefile("/data/scale", old, 1);
	else if(sys->remove("/data/scale") < 0)
		writefile("/data/scale", "", 1);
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

# a one-word setting in /data: the default removes the file (or blanks
# it, if the remove fails), anything else is written padded
saveword(name, w, dflt: string): string
{
	if(w == dflt){
		if(readfile(name) == nil || sys->remove(name) >= 0)
			return nil;
		return writefile(name, "", 1);
	}
	return writefile(name, w+"\n", 1);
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
	return firstword("/data/charge") != "off";
}

setcharge(on, persist: int): string
{
	e := writefile("/dev/charge", onoff(on), 0);
	if(e != nil)
		return e;
	if(persist)
		return saveword("/data/charge", onoff(on), "on");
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
	return firstword("/data/sound") == "on";
}

setsound(on, persist: int): string
{
	e := writefile("/dev/buttonsctl", "sound "+onoff(on), 0);
	if(e != nil)
		return e;
	if(persist)
		return saveword("/data/sound", onoff(on), "off");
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
