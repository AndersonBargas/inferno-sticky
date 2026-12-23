implement Apptest;

#
# Test of lib/appswap: installing over an app must leave the old version
# or the new one, whole, wherever it is cut.
#
#	apptest			makes each state a cut can leave, settles it and checks
#	apptest install		installs versions 1, 2, 3... until it is killed
#	apptest states dir	the first on another file system (a kfs)
#	apptest check		after that and a reboot: is the app whole?
#
# scripts/powerloss-qemu.py app runs all three.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "readdir.m";
	readdir: Readdir;
include "appswap.m";
	swap: Appswap;

Apptest: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

NAME: con "apptest-app";
TOP := "/data/apps";
DIR: string;
NFILES: con 6;
nbad := 0;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	readdir = load Readdir Readdir->PATH;
	swap = load Appswap Appswap->PATH;
	if(readdir == nil || swap == nil || swap->init() != nil){
		sys->print("apptest: cannot load: %r\n");
		raise "fail:load";
	}
	if(argv != nil && tl argv != nil && tl tl argv != nil)
		TOP = hd tl tl argv;
	DIR = TOP+"/"+NAME;
	sys->create(TOP, Sys->OREAD, Sys->DMDIR|8r755);
	what := "";
	if(argv != nil && tl argv != nil)
		what = hd tl argv;
	case what {
	"install" =>
		for(v := 1;; v++){
			install(v);
			sys->print("apptest: version %d\n", v);
		}
	"check" =>
		swap->settle(TOP);
		v := version(DIR);
		if(v <= 0 || leftovers())
			sys->print("apptest: LOST (version %d)\n", v);
		else
			sys->print("apptest: whole, version %d\n", v);
	* =>
		states();
	}
}

states()
{
	# nothing there yet
	clear();
	install(1);
	check("first install", 1);

	# cut while the new version is written
	(d, nil) := swap->begin(TOP, NAME);
	fill(d, 2, 3);
	check("half written", 1);

	(d, nil) = swap->begin(TOP, NAME);
	fill(d, 2, NFILES);
	sys->create(d+"/app", Sys->OWRITE, 8r644);
	check("app file empty", 1);

	# written, not in place
	(d, nil) = swap->begin(TOP, NAME);
	fill(d, 2, NFILES);
	meta(d, 2);
	check("written", 2);

	# between the two renames
	(d, nil) = swap->begin(TOP, NAME);
	fill(d, 3, NFILES);
	meta(d, 3);
	rename(DIR, NAME+".old");
	check("old moved away", 3);

	# the old version half removed
	install(4);
	mkold(3);
	check("old half removed", 4);

	# the old version and nothing else
	rename(DIR, NAME+".old");
	check("only the old", 4);

	# an error gives up the new version
	(d, nil) = swap->begin(TOP, NAME);
	fill(d, 5, 2);
	swap->abandon(TOP, NAME);
	check("abandoned", 4);

	# removal, and one cut in the middle
	if((e := swap->remove(TOP, NAME)) != nil)
		bad("remove: "+e);
	check("removed", 0);
	install(6);
	rename(DIR, NAME+".rm");
	sys->remove(DIR+".rm/app");
	check("half removed", 0);

	# a name in use is not taken
	install(7);
	sys->create(TOP+"/other", Sys->OREAD, Sys->DMDIR|8r755);
	if(rename(TOP+"/other", NAME))
		bad("rename over another folder");
	sys->remove(TOP+"/other");
	check("rename refused", 7);

	clear();
	if(nbad == 0)
		sys->print("apptest: all ok\n");
	else
		sys->print("apptest: %d FAILED\n", nbad);
}

check(what: string, want: int)
{
	swap->settle(TOP);
	v := version(DIR);
	if(v != want)
		bad(sys->sprint("%s: version %d, not %d", what, v, want));
	else if(leftovers())
		bad(what+": something is left behind");
	else
		sys->print("ok   %s\n", what);
}

bad(s: string)
{
	nbad++;
	sys->print("FAIL %s\n", s);
}

install(v: int)
{
	(d, e) := swap->begin(TOP, NAME);
	if(e == nil){
		fill(d, v, NFILES);
		meta(d, v);
		e = swap->commit(TOP, NAME);
	}
	if(e != nil)
		bad(sys->sprint("install %d: %s", v, e));
}

mkold(v: int)
{
	sys->create(DIR+".old", Sys->OREAD, Sys->DMDIR|8r755);
	fill(DIR+".old", v, 2);
}

contents(v, i: int): array of byte
{
	b := array[2000 + 700*i] of byte;
	for(j := 0; j < len b; j++)
		b[j] = byte (v*31 + i*7 + j);
	return b;
}

fill(d: string, v, n: int)
{
	sys->create(d+"/dis", Sys->OREAD, Sys->DMDIR|8r755);
	for(i := 0; i < n; i++)
		put(sys->sprint("%s/dis/f%d", d, i), contents(v, i));
}

meta(d: string, v: int)
{
	put(d+"/app", array of byte sys->sprint("version %d\nrun wm/none\n", v));
}

put(f: string, b: array of byte)
{
	fd := sys->create(f, Sys->OWRITE, 8r644);
	if(fd == nil || sys->write(fd, b, len b) != len b)
		bad(sys->sprint("writing %s: %r", f));
}

# the version in d: 0 there is none, -1 it is not whole
version(d: string): int
{
	(ok, nil) := sys->stat(d);
	if(ok < 0)
		return 0;
	b := array[256] of byte;
	fd := sys->open(d+"/app", Sys->OREAD);
	if(fd == nil || (n := sys->read(fd, b, len b)) <= 0)
		return -1;
	(nil, f) := sys->tokenize(string b[0:n], " \n");
	if(f == nil || tl f == nil)
		return -1;
	v := int hd tl f;
	for(i := 0; i < NFILES; i++){
		w := contents(v, i);
		g := array[len w + 1] of byte;
		fd = sys->open(sys->sprint("%s/dis/f%d", d, i), Sys->OREAD);
		if(fd == nil || sys->readn(fd, g, len g) != len w)
			return -1;
		for(j := 0; j < len w; j++)
			if(g[j] != w[j])
				return -1;
	}
	return v;
}

leftovers(): int
{
	(d, n) := readdir->init(TOP, Readdir->NONE);
	for(i := 0; i < n; i++)
		if(len d[i].name > len NAME && d[i].name[0:len NAME] == NAME)
			return 1;
	return 0;
}

rename(f, name: string): int
{
	d := sys->nulldir;
	d.name = name;
	return sys->wstat(f, d) >= 0;
}

clear()
{
	swap->settle(TOP);
	swap->remove(TOP, NAME);
}
