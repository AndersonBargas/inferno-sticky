implement Neofetch;

#
# neofetch -- the Inferno flame next to what this Sticky is doing.
#
#	neofetch		logo and facts, plain text
#	neofetch -c		with ANSI colours (also when $TERM is set)
#	neofetch -l		facts only, no logo
#
# Every fact is a file read.  The Sticky's own devices are read by their
# '#' names first (#c, #S, #O, #p), so under cpu, where the caller's /dev
# sits in front of ours, the numbers are still the Sticky's; /dev/draw is
# the screen being looked at, the panel or the remote one.  A file that is
# missing (another board, an old kernel) only drops its line.
#
# No `real' anywhere: the kernel has no floating point (soft-float panic).
#

include "sys.m";
	sys: Sys;

include "draw.m";

Neofetch: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# an original flame, 18 columns
logo := array[] of {
	"        ,         ",
	"       / \\        ",
	"      /   \\  ,    ",
	"  ,  / /^\\ \\/ \\   ",
	" / \\/ /   \\   /\\  ",
	"|   \\ \\   / \\/  | ",
	" \\   \\ \\ / /   /  ",
	"  '-._\\ V /_.-'   ",
	"      '---'       ",
};

# one colour per logo row: yellow tips, orange body, red base
logocol := array[] of {
	"93", "93", "93", "33", "33", "33", "91", "31", "31",
};

colour := 0;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;

	nologo := 0;
	if(readf("/env/TERM") != nil)
		colour = 1;
	if(argv != nil)
		argv = tl argv;
	for(; argv != nil; argv = tl argv){
		case hd argv {
		"-c" =>	colour = 1;
		"-n" =>	colour = 0;
		"-l" =>	nologo = 1;
		* =>
			sys->fprint(sys->fildes(2), "usage: neofetch [-c] [-n] [-l]\n");
			raise "fail:usage";
		}
	}

	facts := gather();
	out := "";
	n := len facts;
	if(!nologo && len logo > n)
		n = len logo;
	for(i := 0; i < n; i++){
		line := "";
		if(!nologo){
			if(i < len logo)
				line = paint(logocol[i], logo[i]);
			else
				line = pad("", len logo[0]);
			line += "  ";
		}
		if(i < len facts)
			line += facts[i];
		out += trimr(line) + "\n";
	}
	b := array of byte out;
	sys->write(sys->fildes(1), b, len b);
}

# --- the facts -----------------------------------------------------------

gather(): array of string
{
	l: list of string;

	user := first(readf2("#c/user", "/dev/user"));
	if(user == nil)
		user = "inferno";
	host := first(readf2("#c/sysname", "/dev/sysname"));
	if(host == nil)
		host = "sticky";
	title := user + "@" + host;
	l = paint("1;33", user) + "@" + paint("1;33", host) :: l;
	l = padc("", len title, '-') :: l;

	l = kv("OS", "Inferno " + osversion()) :: l;
	if((k := kernel()) != nil)
		l = kv("Kernel", k) :: l;
	l = kv("Host", hostname()) :: l;
	if((u := uptime()) != nil)
		l = kv("Uptime", u) :: l;
	if((p := procs()) != nil)
		l = kv("Procs", p) :: l;
	l = kv("Shell", "sh") :: l;
	if((d := display()) != nil)
		l = kv("Display", d) :: l;
	l = kv("CPU", cpu()) :: l;
	if((j := jit()) != nil)
		l = kv("JIT", j) :: l;
	if((m := pools()) != nil)
		l = kv("Memory", m) :: l;
	if((r := ram()) != nil)
		l = kv("RAM", r) :: l;
	if((bt := battery()) != nil)
		l = kv("Battery", bt) :: l;
	(w, ip) := wifi();
	if(w != nil)
		l = kv("Wi-Fi", w) :: l;
	if(ip != nil)
		l = kv("IP", ip) :: l;
	if(colour){
		l = "" :: l;
		s := "";
		for(c := 0; c < 8; c++)
			s += sys->sprint("\u001b[4%dm   ", c);
		l = s + "\u001b[0m" :: l;
	}

	a := array[len l] of string;
	for(i := len a - 1; i >= 0; i--){
		a[i] = hd l;
		l = tl l;
	}
	return a;
}

kv(k, v: string): string
{
	return paint("1;33", k + ":") + pad("", 9 - len k) + v;
}

osversion(): string
{
	v := first(readf2("#c/sysctl", "/dev/sysctl"));
	if(v == nil)
		return "Fourth Edition";
	return v;
}

# "kernel: inferno 52ef8c68" on the first line of #O/ota (the git commit
# the kernel was built from; older kernels have no such line)
kernel(): string
{
	s := first(readf2("#O/ota", "/dev/ota"));
	if(prefix("kernel: ", s))
		return s[len "kernel: ":];
	return nil;
}

hostname(): string
{
	# the e-ink panel's control file is the Sticky's mark
	if(readf("#S/epdctl") != nil || readf("#S/battery") != nil)
		return "Seeed reTerminal Sticky (ESP32-S3)";
	return "ESP32-S3";
}

uptime(): string
{
	ms := big 0;
	s := readf2("#c/msec", "/dev/msec");
	if(s == nil)
		return nil;
	ms = big trim(s);
	t := int (ms / big 1000);
	d := t / 86400;
	h := (t / 3600) % 24;
	m := (t / 60) % 60;
	r := "";
	if(d > 0)
		r += sys->sprint("%dd ", d);
	if(d > 0 || h > 0)
		r += sys->sprint("%dh ", h);
	if(d == 0 && h == 0 && m == 0)
		return sys->sprint("%ds", t % 60);
	return r + sys->sprint("%dm", m);
}

procs(): string
{
	fd := sys->open("#p", Sys->OREAD);
	if(fd == nil)
		fd = sys->open("/prog", Sys->OREAD);
	if(fd == nil)
		return nil;
	n := 0;
	for(;;){
		(k, nil) := sys->dirread(fd);
		if(k <= 0)
			break;
		n += k;
	}
	return string n;
}

# the screen in front of us: the panel, or the caller's under cpu
display(): string
{
	remote := 0;
	(ok, nil) := sys->stat("/n/client/dev");
	if(ok >= 0)
		remote = 1;
	(w, h) := screensize();
	scale := 0;
	e := readf("#S/epdctl");
	if(prefix("scale ", e))
		scale = int trim(e[len "scale ":]);
	if(remote){
		if(w > 0)
			return sys->sprint("%dx%d, remote (cpu)", w, h);
		return "remote (cpu)";
	}
	if(scale > 0 || readf("#S/epdctl") != nil){
		if(w <= 0){
			w = 800 / scale;
			h = 480 / scale;
		}
		return sys->sprint("%dx%d e-ink (scale %d)", w, h, scale);
	}
	if(w > 0)
		return sys->sprint("%dx%d", w, h);
	return nil;
}

# /dev/draw/new: 12 fields of 12 bytes; 4..7 are the screen's rectangle
screensize(): (int, int)
{
	fd := sys->open("/dev/draw/new", Sys->OREAD);
	if(fd == nil)
		return (0, 0);
	b := array[12*12] of byte;
	n := sys->read(fd, b, len b);
	fd = nil;
	if(n < 12*12)
		return (0, 0);
	(nil, f) := sys->tokenize(string b[0:n], " ");
	v := array[12] of int;
	for(i := 0; i < 12 && f != nil; i++){
		v[i] = int hd f;
		f = tl f;
	}
	return (v[6] - v[4], v[7] - v[5]);
}

# "profile=balanced cpu=160 ..." in #S/power
cpu(): string
{
	s := "Xtensa LX7 x2";
	p := readf2("#S/power", "/dev/power");
	mhz := field(p, "cpu");
	prof := field(p, "profile");
	if(mhz != nil)
		s += " @ " + mhz + " MHz";
	if(prof != nil)
		s += " (" + prof + ")";
	return s;
}

jit(): string
{
	s := trim(readf2("#c/jit", "/dev/jit"));
	case s {
	"" =>	return nil;
	"0" =>	return "off (interpreted)";
	"1" =>	return "on (Xtensa)";
	* =>	return "on (level " + s + ")";
	}
}

# #c/memory: cursize maxsize hw nalloc nfree nbrk max name, per pool
pools(): string
{
	s := readf2("#c/memory", "/dev/memory");
	if(s == nil)
		return nil;
	r := "";
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " \t");
		if(n < 8)
			continue;
		cur := int hd f;
		for(i := 0; i < 7; i++)
			f = tl f;
		if(r != nil)
			r += " ";
		r += hd f + " " + kb(cur);
	}
	return r;
}

# #S/memstat: "sram 41/60K kernel 356K\npsram 1460/7792K fb 400K"
ram(): string
{
	s := readf2("#S/memstat", "/dev/memstat");
	if(s == nil)
		return nil;
	r := "";
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " ");
		if(n < 2 || hd tl f == "0/0K")
			continue;
		if(r != nil)
			r += ", ";
		r += hd f + " " + hd tl f;
	}
	return r;
}

# "voltage=4050mV current=-120mA percent=87% ... status=discharging"
battery(): string
{
	s := readf2("#S/battery", "/dev/battery");
	if(s == nil)
		return nil;
	pct := field(s, "percent");
	mv := int field(s, "voltage");
	st := field(s, "status");
	if(pct == nil)
		return nil;
	r := pct;
	if(mv > 0)
		r += sys->sprint(", %d.%.2dV", mv / 1000, (mv % 1000) / 10);
	if(st != nil)
		r += ", " + st;
	return r;
}

# the station's network (ifstats: "ssid ..." and "rssi ..." lines, empty
# and 0 while not associated) and
# the first address that is not loopback
wifi(): (string, string)
{
	w: string;
	for(i := 0; i < 2; i++){
		st := readf(sys->sprint("/net/ether%d/ifstats", i));
		if(st == nil)
			continue;
		(nil, lines) := sys->tokenize(st, "\n");
		link := 0;
		ssid, rssi: string;
		for(; lines != nil; lines = tl lines){
			l := hd lines;
			if(prefix("link 1", l))
				link = 1;
			else if(prefix("ssid ", l) && len l > 5)
				ssid = l[5:];
			else if(prefix("rssi ", l) && l != "rssi 0")
				rssi = l[5:];
		}
		if(ssid == nil)
			continue;
		w = ssid;
		if(!link)
			w += " (down)";
		else if(rssi != nil)
			w += ", " + rssi + " dBm";
		break;
	}
	return (w, ipaddr());
}

ipaddr(): string
{
	for(i := 0; i < 4; i++){
		s := readf(sys->sprint("/net/ipifc/%d/status", i));
		if(s == nil)
			continue;
		(nil, lines) := sys->tokenize(s, "\n");
		for(; lines != nil; lines = tl lines){
			l := hd lines;
			if(l == nil || (l[0] != '\t' && l[0] != ' '))
				continue;
			(n, f) := sys->tokenize(l, " \t");
			if(n < 1)
				continue;
			a := hd f;
			if(prefix("127.", a) || a == "::1" || prefix("0.0.0.0", a) || a == "::")
				continue;
			return a;
		}
	}
	return nil;
}

# --- little helpers -------------------------------------------------------

readf(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	s := "";
	b := array[1024] of byte;
	while((n := sys->read(fd, b, len b)) > 0)
		s += string b[0:n];
	if(s == nil)
		return nil;
	return s;
}

readf2(a, b: string): string
{
	s := readf(a);
	if(s == nil)
		s = readf(b);
	return s;
}

# first line, without the newline
first(s: string): string
{
	for(i := 0; i < len s; i++)
		if(s[i] == '\n')
			return s[0:i];
	return s;
}

# the value of key=value in a line of such pairs
field(s, key: string): string
{
	(nil, f) := sys->tokenize(s, " \t\n");
	for(; f != nil; f = tl f)
		if(prefix(key + "=", hd f))
			return (hd f)[len key + 1:];
	return nil;
}

prefix(p, s: string): int
{
	return len s >= len p && s[0:len p] == p;
}

trim(s: string): string
{
	i := 0;
	while(i < len s && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
		i++;
	j := len s;
	while(j > i && (s[j-1] == ' ' || s[j-1] == '\t' || s[j-1] == '\n'))
		j--;
	return s[i:j];
}

trimr(s: string): string
{
	j := len s;
	while(j > 0 && s[j-1] == ' ')
		j--;
	return s[0:j];
}

pad(s: string, n: int): string
{
	return padc(s, n, ' ');
}

padc(s: string, n: int, c: int): string
{
	for(i := len s; i < n; i++)
		s[len s] = c;
	return s;
}

kb(n: int): string
{
	if(n >= 10*1024*1024)
		return sys->sprint("%dM", n / (1024*1024));
	return sys->sprint("%dK", (n + 1023) / 1024);
}

paint(c, s: string): string
{
	if(!colour)
		return s;
	return "\u001b[" + c + "m" + s + "\u001b[0m";
}
