implement App;

# app: start an app installed from Virgil's catalog (apps/README.md)
#
#	app		lists the installed apps: name, title
#	app name [arg ...]	runs it, the way Virgil's Open does
#
# An app lives in /n/sd/apps/<name> (the microSD card) or
# /data/apps/<name>, with its meta file `app' (the run line, the title)
# and its own dis tree, which is joined after /dis in a namespace of
# its own.  The start menu's Apps > entries run `app <name>'.
#
# This does what lib/sysupdate's run does without loading lib/sysupdate,
# which brings https, json and keyring with it and would stay loaded as
# long as the app runs.

include "sys.m";
	sys: Sys;
include "draw.m";
include "readdir.m";
	readdir: Readdir;

App: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Command: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

DIRS: con "/n/sd/apps /data/apps";	# the card first, as lib/sysupdate

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	readdir = load Readdir Readdir->PATH;
	if(readdir == nil)
		fail(sys->sprint("cannot load %s: %r", Readdir->PATH));
	if(argv != nil)
		argv = tl argv;
	if(argv == nil){
		listapps();
		return;
	}
	name := hd argv;
	if(!goodname(name))
		fail(sys->sprint("bad name %q", name));
	(dir, run) := find(name);
	if(dir == nil)
		fail(sys->sprint("%s is not installed", name));
	(nil, rv) := sys->tokenize(run, " \t");
	if(rv == nil)
		fail(sys->sprint("%s has nothing to run", name));
	path := hd rv;
	if(len path < 4 || path[len path-4:] != ".dis")
		path += ".dis";
	if(path[0] != '/')
		path = "/dis/"+path;
	for(a := tl argv; a != nil; a = tl a)
		rv = append(rv, hd a);

	# a group of its own: the wm ends a program by its group, and an app
	# that makes none would take the shell or the toolbar with it
	sys->pctl(Sys->FORKNS|Sys->NEWPGRP, nil);
	bindtree(dir+"/dis", "/dis");
	sys->chdir(dir);
	c := load Command path;
	if(c == nil)
		fail(sys->sprint("cannot load %s: %r", path));
	readdir = nil;
	c->init(ctxt, rv);
}

listapps()
{
	(nil, dirs) := sys->tokenize(DIRS, " ");
	seen: list of string;
	for(; dirs != nil; dirs = tl dirs){
		(d, n) := readdir->init(hd dirs, Readdir->NAME);
		for(i := 0; i < n; i++){
			if((d[i].mode & Sys->DMDIR) == 0 || !goodname(d[i].name) || member(d[i].name, seen))
				continue;
			(nil, title) := meta(hd dirs+"/"+d[i].name);
			if(title != nil){
				seen = d[i].name :: seen;
				sys->print("%s\t%s\n", d[i].name, title);
			}
		}
	}
}

find(name: string): (string, string)
{
	(nil, dirs) := sys->tokenize(DIRS, " ");
	for(; dirs != nil; dirs = tl dirs){
		dir := hd dirs+"/"+name;
		(run, nil) := meta(dir);
		if(run != nil)
			return (dir, run);
	}
	return (nil, nil);
}

# the run line and the title (the name when it has none) of the app in
# dir; nil, nil when there is none
meta(dir: string): (string, string)
{
	fd := sys->open(dir+"/app", Sys->OREAD);
	if(fd == nil)
		return (nil, nil);
	buf := array[4096] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return (nil, nil);
	run, title: string;
	(nil, lines) := sys->tokenize(string buf[0:n], "\n");
	for(; lines != nil; lines = tl lines){
		l := hd lines;
		for(i := 0; i < len l && l[i] != ' ' && l[i] != '\t'; i++)
			;
		v := "";
		if(i < len l)
			v = l[i+1:];
		case l[0:i] {
		"run" =>	run = v;
		"title" =>	title = v;
		}
	}
	if(run == nil)
		return (nil, nil);
	if(title == nil){
		(nil, f) := sys->tokenize(dir, "/");
		for(; tl f != nil; f = tl f)
			;
		title = hd f;
	}
	return (run, title);
}

# as lib/sysupdate: join the app's tree after the system's, folder by
# folder, so a folder the system has too (/dis/lib) gets both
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

member(s: string, l: list of string): int
{
	for(; l != nil; l = tl l)
		if(hd l == s)
			return 1;
	return 0;
}

append(l: list of string, s: string): list of string
{
	if(l == nil)
		return s :: nil;
	return hd l :: append(tl l, s);
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "app: %s\n", s);
	raise "fail:"+s;
}
