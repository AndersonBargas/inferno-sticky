implement Sysupdate;

#
# Updates over the air and apps from outside (module/sysupdate.m).
#

include "sys.m";
	sys: Sys;

include "draw.m";

include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;

include "json.m";
	json: JSON;
	JValue: import json;

include "keyring.m";
	keyring: Keyring;

include "readdir.m";
	readdir: Readdir;

include "https.m";
	https: Https;

include "appswap.m";
include "sysupdate.m";

Command: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

MAXAPP: con 1024*1024;		# biggest package taken into /data (bytes): it is held in memory while checked
MAXSDAPP: con 2*1024*1024;	# and onto the microSD card
MAXDATAFILE: con 256*1024;	# biggest file /data takes (os/esp32s3/ramfs.c: Maxfile)
MAXMANIFEST: con 64*1024;

init(): string
{
	sys = load Sys Sys->PATH;
	bufio = load Bufio Bufio->PATH;
	json = load JSON JSON->PATH;
	keyring = load Keyring Keyring->PATH;
	readdir = load Readdir Readdir->PATH;
	https = load Https Https->PATH;
	if(bufio == nil || json == nil || keyring == nil || readdir == nil || https == nil)
		return sys->sprint("sysupdate: cannot load a module: %r");
	json->init(bufio);
	return nil;
}

#
# The system
#

ota(): ref Ota
{
	o := ref Ota(0, "no /dev/ota", nil, nil, 0, -1, 0);
	s := readfile("/dev/ota");
	if(s == nil)
		return o;
	o.why = nil;
	o.ok = 1;
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines){
		l := hd lines;
		(nf, f) := sys->tokenize(l, " ;");
		if(nf < 2)
			continue;
		case hd f {
		"kernel:" =>
			# "kernel: inferno 3fa1b2c4"
			if(nf >= 3)
				o.commit = hd tl tl f;
		"ota:" =>
			if(hd tl f == "off:"){
				o.ok = 0;
				o.why = prefixcut(l, "ota: off: ");
			}
		"boot:" =>
			if(hd tl f == "on"){
				o.trial = 1;
				if(nf >= 5 && hd tl tl tl f != "no")
					o.left = int hd tl tl tl f;
			}
		"next" =>
			o.staged = 1;
		}
	}
	# the release name, when the last one written is the one running
	(nr, r) := sys->tokenize(readfile(RELEASE), " \n");
	if(nr >= 2 && o.commit != nil && prefix(o.commit, hd tl r))
		o.version = hd r;
	return o;
}

prefix(p, s: string): int
{
	return len p >= 7 && len p <= len s && s[0:len p] == p;
}

prefixcut(s, p: string): string
{
	if(len s >= len p && s[0:len p] == p)
		return s[len p:];
	return s;
}

latest(): (ref Release, string)
{
	src := LATEST;
	if((u := trim(readfile(UPDATESRC))) != nil){
		src = u;
		if(src[len src-1] != '/')
			src += "/";
	}
	(fd, n, e) := https->get(src+"manifest.json");
	if(e != nil)
		return (nil, e);
	if(n > MAXMANIFEST)
		return (nil, "manifest too big");
	b := bufio->fopen(fd, Bufio->OREAD);
	(v, je) := json->readjson(b);
	if(je != nil)
		return (nil, "manifest: "+je);
	r := ref Release(jstr(v, "version"), jstr(v, "commit"), jstr(v, "date"), jstr(v, "board"),
			nil, nil, nil);
	# the parts are named releases/download/<tag>/<file>: pin the tag,
	# so a release cut mid-download cannot mix two versions
	r.base = "https://github.com/"+REPO+"/releases/download/"+r.version+"/";
	if(src != LATEST)
		r.base = src;
	parts := v.get("parts");
	if(parts != nil && parts.isarray()){
		pick a := parts {
		Array =>
			for(i := 0; i < len a.a; i++){
				p := ref Part(jstr(a.a[i], "file"), jint(a.a[i], "size"), jstr(a.a[i], "sha256"));
				case jstr(a.a[i], "name") {
				"kernel" =>	r.kernel = p;
				"rootfs" =>	r.rootfs = p;
				}
			}
		}
	}
	if(r.version == nil || r.commit == nil || r.kernel == nil || r.rootfs == nil)
		return (nil, "manifest without version, commit, kernel or rootfs");
	if(r.board != nil && r.board != BOARD)
		return (nil, "the release is for "+r.board);
	return (r, nil);
}

jstr(v: ref JValue, k: string): string
{
	x := v.get(k);
	if(x == nil)
		return nil;
	pick s := x {
	String =>
		return s.s;
	}
	return nil;
}

jint(v: ref JValue, k: string): int
{
	x := v.get(k);
	if(x == nil)
		return -1;
	pick i := x {
	Int =>
		return int i.value;
	}
	return -1;
}

newer(r: ref Release, o: ref Ota): int
{
	if(r == nil)
		return 0;
	if(o == nil || o.commit == nil)
		return 1;
	return !prefix(o.commit, r.commit);
}

install(r: ref Release, progress: chan of string): string
{
	o := ota();
	if(!o.ok)
		return "no over-the-air updates on this unit: update it by cable";
	if(o.trial)
		return "confirm this version first";
	if(o.staged)
		cancel();
	e := fetchto(r.base+r.kernel.file, "/dev/otakernel", r.kernel, "system", progress);
	if(e == nil)
		e = fetchto(r.base+r.rootfs.file, "/dev/otarootfs", r.rootfs, "files", progress);
	if(e != nil)
		return e;
	progress <-= "Checking...";
	if((e = ctl("commit")) != nil)
		return e;
	writefile(RELEASE, r.version+" "+r.commit+"\n");
	return nil;
}

# download url into the file (a slot of the flash), with its sum
fetchto(url, file: string, p: ref Part, what: string, progress: chan of string): string
{
	progress <-= "Connecting...";
	(in, n, e) := https->get(url);
	if(e != nil)
		return e;
	if(n >= 0 && p.size >= 0 && n != p.size)
		return sys->sprint("%s: %d bytes, the manifest says %d", p.file, n, p.size);
	out := sys->open(file, Sys->OWRITE);
	if(out == nil)
		return sys->sprint("cannot open %s: %r", file);
	buf := array[8192] of byte;
	ds: ref Keyring->DigestState;
	got := 0;
	last := -1;
	# read no more than the manifest's size: what a server or the
	# network adds after it is not part of the image, and the SHA-256
	# below decides whether those bytes are the right ones
	m := 0;
	for(;;){
		want := len buf;
		if(p.size >= 0 && p.size-got < want)
			want = p.size-got;
		if(want <= 0)
			break;
		if((m = sys->read(in, buf, want)) <= 0)
			break;
		ds = keyring->sha256(buf, m, nil, ds);
		if(sys->write(out, buf, m) != m)
			return sys->sprint("writing %s: %r", file);
		got += m;
		if(p.size > 0){
			pc := got*100/p.size;
			if(pc/5 != last/5){
				last = pc;
				progress <-= sys->sprint("Downloading %s  %d%%", what, pc);
			}
		}
	}
	if(m < 0)
		return sys->sprint("reading %s: %r", p.file);
	if(got != p.size)
		return sys->sprint("%s cut short: %d of %d bytes", p.file, got, p.size);
	d := array[Keyring->SHA256dlen] of byte;
	keyring->sha256(nil, 0, d, ds);
	if(hex(d) != lower(p.sha256))
		return p.file+": SHA-256 does not match the manifest";
	out = nil;	# closes the slot
	return nil;
}

confirm(): string
{
	return ctl("confirm");
}

rollback(): string
{
	return ctl("rollback");
}

cancel(): string
{
	return ctl("cancel");
}

reboot(): string
{
	return ctl("reboot");
}

ctl(c: string): string
{
	fd := sys->open("/dev/otactl", Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("no /dev/otactl: %r");
	if(sys->fprint(fd, "%s", c) < 0)
		return sys->sprint("%r");
	return nil;
}

#
# Apps
#

sources(): list of string
{
	l := CATALOG :: nil;
	(nil, lines) := sys->tokenize(readfile(SOURCES), "\n");
	for(; lines != nil; lines = tl lines){
		s := trim(hd lines);
		if(s != nil && s[0] != '#')
			l = s :: l;
	}
	return rev(l);
}

catalog(): (array of ref App, string)
{
	# every catalog at once: one that does not answer costs its
	# timeout once, not once per catalog
	srcs := sources();
	rc := chan of (int, list of ref App, string);
	n := 0;
	for(sl := srcs; sl != nil; sl = tl sl)
		spawn readone(n++, hd sl, rc);
	got := array[n] of list of ref App;
	errs := array[n] of string;
	for(i := 0; i < n; i++){
		(k, l, e) := <-rc;
		got[k] = l;
		errs[k] = e;
	}
	# in the order of the sources: the first catalog wins a name
	all: list of ref App;
	err: string;
	for(i = 0; i < n; i++){
		if(errs[i] != nil && err == nil)
			err = errs[i];
		for(l := got[i]; l != nil; l = tl l)
			if(!have(all, (hd l).name))
				all = hd l :: all;
	}
	return (sortapps(all), err);
}

readone(k: int, url: string, rc: chan of (int, list of ref App, string))
{
	(l, e) := readcatalog(url);
	rc <-= (k, l, e);
}

have(l: list of ref App, name: string): int
{
	for(; l != nil; l = tl l)
		if((hd l).name == name)
			return 1;
	return 0;
}

readcatalog(url: string): (list of ref App, string)
{
	(fd, nil, e) := https->get(url);
	if(e != nil)
		return (nil, e);
	b := bufio->fopen(fd, Bufio->OREAD);
	base := url;
	for(i := len base - 1; i >= 0; i--)
		if(base[i] == '/'){
			base = base[0:i+1];
			break;
		}
	l: list of ref App;
	while((s := b.gets('\n')) != nil){
		s = trim(s);
		if(s == nil || s[0] == '#')
			continue;
		(nf, f) := sys->tokenize(s, "\t");
		if(nf < 7)
			continue;
		a := ref App;
		a.name = hd f; f = tl f;
		a.version = hd f; f = tl f;
		a.size = int hd f; f = tl f;
		a.sha256 = lower(hd f); f = tl f;
		a.url = hd f; f = tl f;
		a.run = hd f; f = tl f;
		a.title = hd f; f = tl f;
		if(f != nil)
			a.desc = hd f;
		a.source = url;
		if(!goodname(a.name))
			continue;
		if(!(len a.url > 8 && (a.url[0:8] == "https://" || a.url[0:7] == "http://")))
			a.url = base+a.url;
		l = a :: l;
	}
	return (l, nil);
}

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

# the card when it is mounted (sdcard.m: a kfs on /n/sd)
appdir(): string
{
	(ok, d) := sys->stat("/n/sd");
	if(ok >= 0 && d.dtype == 'M')
		return SDAPPDIR;
	return APPDIR;
}

# the card's apps first: an app there hides a copy left in /data
installed(): array of ref App
{
	l: list of ref App;
	for(dirs := SDAPPDIR :: APPDIR :: nil; dirs != nil; dirs = tl dirs){
		(d, n) := readdir->init(hd dirs, Readdir->NAME);
		for(i := 0; i < n; i++)
			if(d[i].mode & Sys->DMDIR && goodname(d[i].name) && !inlist(d[i].name, l) &&
			   (a := readmeta(hd dirs, d[i].name)) != nil)
				l = a :: l;
	}
	return sortapps(l);
}

inlist(name: string, l: list of ref App): int
{
	for(; l != nil; l = tl l)
		if((hd l).name == name)
			return 1;
	return 0;
}

lookup(name: string): ref App
{
	if(!goodname(name))
		return nil;
	if((a := readmeta(SDAPPDIR, name)) != nil)
		return a;
	return readmeta(APPDIR, name);
}

readmeta(top, name: string): ref App
{
	s := readfile(top+"/"+name+"/app");
	if(s == nil)
		return nil;
	a := ref App;
	a.name = name;
	a.dir = top+"/"+name;
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines){
		(k, v) := split(hd lines);
		case k {
		"version" =>	a.version = v;
		"title" =>	a.title = v;
		"run" =>	a.run = v;
		"desc" =>	a.desc = v;
		"source" =>	a.source = v;
		"sha256" =>	a.sha256 = v;
		}
	}
	if(a.run == nil)
		return nil;
	if(a.title == nil)
		a.title = name;
	return a;
}

addapp(a: ref App, progress: chan of string): string
{
	if(!goodname(a.name))
		return "bad app name";
	top := appdir();
	max := MAXAPP;
	if(top == SDAPPDIR)
		max = MAXSDAPP;
	if(a.size > max)
		return toobig(a, a.size, top);
	progress <-= "Connecting...";
	(fd, n, e) := https->get(a.url);
	if(e != nil)
		return e;
	if(n > max)
		return toobig(a, n, top);
	# the whole package in memory, checked before anything is written
	size := a.size;
	if(size <= 0)
		size = n;
	if(size <= 0)
		size = max;
	buf := array[size] of byte;
	got := 0;
	last := -1;
	while(got < len buf && (m := sys->read(fd, buf[got:], len buf - got)) > 0){
		got += m;
		pc := got*100/len buf;
		if(pc/10 != last/10){
			last = pc;
			progress <-= sys->sprint("Downloading %d%%", pc);
		}
	}
	if(a.size > 0 && got != a.size)
		return sys->sprint("package cut short: %d of %d bytes", got, a.size);
	buf = buf[0:got];
	d := array[Keyring->SHA256dlen] of byte;
	keyring->sha256(buf, len buf, d, nil);
	if(a.sha256 == nil || hex(d) != a.sha256)
		return "the package does not match its SHA-256 in the catalog";

	progress <-= "Installing...";
	mkdir(top);
	# the package is checked: unpack it beside the old version, which
	# stays until the new one is whole (module/appswap.m)
	swap := load Appswap Appswap->PATH;
	if(swap == nil)
		return sys->sprint("cannot load %s: %r", Appswap->PATH);
	if((e = swap->init()) != nil)
		return e;
	dir: string;
	(dir, e) = swap->begin(top, a.name);
	if(e != nil)
		return e;
	maxfile := MAXDATAFILE;
	if(top == SDAPPDIR)
		maxfile = max;
	if((e = untar(buf, dir, maxfile)) != nil){
		swap->abandon(top, a.name);
		return beside(e, top, a.name);
	}
	meta := "version "+a.version+"\ntitle "+a.title+"\nrun "+a.run+"\n"+
		"desc "+a.desc+"\nsource "+a.source+"\nsha256 "+a.sha256+"\n";
	# last: it says that the rest is there
	if((e = writefile(dir+"/app", meta)) != nil){
		swap->abandon(top, a.name);
		return beside(e, top, a.name);
	}
	if((e = swap->commit(top, a.name)) != nil){
		swap->abandon(top, a.name);
		return e;
	}
	# installed on the card: a copy in /data is only taking room
	if(top != APPDIR && readmeta(APPDIR, a.name) != nil)
		swap->remove(APPDIR, a.name);
	return nil;
}

# both versions have to fit for a moment
beside(e, top, name: string): string
{
	if(readmeta(top, name) == nil)
		return e;
	return e+"; the installed version stays: if there is no room for both, remove it first";
}

toobig(a: ref App, n: int, top: string): string
{
	if(top == APPDIR)
		return sys->sprint("%s takes %d KB: it needs a microSD card (Virgil, Apps)", a.title, (n+1023)/1024);
	return sys->sprint("%s is too big (%d KB)", a.title, (n+1023)/1024);
}

removeapp(name: string): string
{
	if((a := lookup(name)) == nil)
		return "no app "+name;
	swap := load Appswap Appswap->PATH;
	if(swap == nil)
		return sys->sprint("cannot load %s: %r", Appswap->PATH);
	if((e := swap->init()) != nil)
		return e;
	return swap->remove(a.dir[0:len a.dir - len name - 1], name);
}

# ustar: 512-byte headers, the data padded to 512; only regular files
# and directories, and only names that stay under dir
untar(b: array of byte, dir: string, maxfile: int): string
{
	nfiles := 0;
	for(o := 0; o+512 <= len b; ){
		h := b[o:o+512];
		if(h[0] == byte 0)
			break;
		name := cstr(h[0:100]);
		size := octal(h[124:136]);
		typ := int h[156];
		pfx := cstr(h[345:500]);
		if(string h[257:262] == "ustar" && pfx != nil)
			name = pfx+"/"+name;
		o += 512;
		if(size < 0 || o+size > len b)
			return "bad package (tar)";
		while(len name > 2 && name[0:2] == "./")
			name = name[2:];
		while(name != nil && name[len name-1] == '/')
			name = name[0:len name-1];
		if(name == nil || name == "."){
			o += (size+511) & ~511;
			continue;
		}
		if(!safepath(name))
			return "bad file name in the package: "+name;
		if(size > maxfile)
			return sys->sprint("%s is %d KB; /data takes files up to %d KB: it needs a microSD card", name, size/1024, maxfile/1024);
		case typ {
		'5' =>
			mkdirs(dir+"/"+name);
		'0' or 0 =>
			mkdirs(dir+"/"+parent(name));
			fd := sys->create(dir+"/"+name, Sys->OWRITE, 8r644);
			if(fd == nil)
				return sys->sprint("cannot create %s: %r", name);
			if(size > 0 && sys->write(fd, b[o:o+size], size) != size)
				return sys->sprint("writing %s: %r", name);
			nfiles++;
		* =>
			;	# links and the rest: not taken
		}
		o += (size+511) & ~511;
	}
	if(nfiles == 0)
		return "empty package";
	return nil;
}

safepath(s: string): int
{
	if(s[0] == '/')
		return 0;
	(nil, l) := sys->tokenize(s, "/");
	for(; l != nil; l = tl l)
		if(hd l == ".." || hd l == ".")
			return 0;
	return 1;
}

parent(s: string): string
{
	for(i := len s - 1; i >= 0; i--)
		if(s[i] == '/')
			return s[0:i];
	return "";
}

cstr(b: array of byte): string
{
	for(i := 0; i < len b; i++)
		if(b[i] == byte 0)
			break;
	return string b[0:i];
}

octal(b: array of byte): int
{
	n := 0;
	for(i := 0; i < len b; i++){
		c := int b[i];
		if(c == ' ' && n == 0)
			continue;
		if(c < '0' || c > '7')
			break;
		n = n*8 + c-'0';
	}
	return n;
}

mkdir(d: string): int
{
	(ok, nil) := sys->stat(d);
	if(ok >= 0)
		return 1;
	fd := sys->create(d, Sys->OREAD, Sys->DMDIR|8r755);
	return fd != nil;
}

mkdirs(d: string)
{
	if(d == nil || d == "/")
		return;
	(ok, nil) := sys->stat(d);
	if(ok >= 0)
		return;
	mkdirs(parent(d));
	mkdir(d);
}

#
# Running an app: its dis/ goes after the system's /dis, directory by
# directory (a union only merges one level: /dis/wm would otherwise
# hide the app's dis/wm), in a namespace of its own.
#

run(ctxt: ref Draw->Context, a: ref App): string
{
	if(a == nil || a.run == nil)
		return "nothing to run";
	(nil, argv) := sys->tokenize(a.run, " \t");
	if(argv == nil)
		return "nothing to run";
	path := hd argv;
	if(len path < 4 || path[len path-4:] != ".dis")
		path += ".dis";
	if(path[0] != '/')
		path = "/dis/"+path;
	r := chan of string;
	dir := a.dir;
	if(dir == nil)
		dir = APPDIR+"/"+a.name;
	spawn runproc(ctxt, dir, path, argv, r);
	return <-r;
}

# The program keeps only the standard descriptors.  A copy of the caller's
# (FORKFD) holds the caller's connection to the wm open: Virgil closed, but
# its window stayed on the screen, dead, for as long as the app was open.
runproc(ctxt: ref Draw->Context, dir, path: string, argv: list of string, r: chan of string)
{
	sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	bindtree(dir+"/dis", "/dis");
	sys->chdir(dir);
	c := load Command path;
	if(c == nil){
		r <-= sys->sprint("cannot load %s: %r", path);
		return;
	}
	r <-= nil;
	c->init(ctxt, argv);
}

bindtree(src, dst: string)
{
	if(sys->bind(src, dst, Sys->MAFTER) < 0)
		return;
	(d, n) := readdir->init(src, Readdir->NONE);
	for(i := 0; i < n; i++)
		if(d[i].mode & Sys->DMDIR){
			(ok, st) := sys->stat(dst+"/"+d[i].name);
			# a directory the system has too: merge it as well
			if(ok >= 0 && st.mode & Sys->DMDIR &&
			   (st.qid.path != d[i].qid.path || st.dtype != d[i].dtype || st.dev != d[i].dev))
				bindtree(src+"/"+d[i].name, dst+"/"+d[i].name);
		}
}

#
# Little helpers
#

sortapps(l: list of ref App): array of ref App
{
	a := array[len l] of ref App;
	for(i := 0; l != nil; l = tl l)
		a[i++] = hd l;
	# a few apps: insertion sort by title
	for(i = 1; i < len a; i++)
		for(j := i; j > 0 && lower(a[j].title) < lower(a[j-1].title); j--)
			(a[j], a[j-1]) = (a[j-1], a[j]);
	return a;
}

hex(d: array of byte): string
{
	s := "";
	for(i := 0; i < len d; i++)
		s += sys->sprint("%.2ux", int d[i]);
	return s;
}

lower(s: string): string
{
	for(i := 0; i < len s; i++)
		if(s[i] >= 'A' && s[i] <= 'Z')
			s[i] += 'a'-'A';
	return s;
}

trim(s: string): string
{
	while(s != nil && (s[0] == ' ' || s[0] == '\t'))
		s = s[1:];
	while(s != nil && (s[len s-1] == ' ' || s[len s-1] == '\n' || s[len s-1] == '\r' || s[len s-1] == '\t'))
		s = s[0:len s-1];
	return s;
}

split(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == ' ')
			return (s[0:i], s[i+1:]);
	return (s, "");
}

rev(l: list of string): list of string
{
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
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

writefile(f, s: string): string
{
	fd := sys->create(f, Sys->OWRITE, 8r644);
	if(fd == nil)
		return sys->sprint("cannot write %s: %r", f);
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("cannot write %s: %r", f);
	return nil;
}
