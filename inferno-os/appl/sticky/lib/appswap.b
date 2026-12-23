implement Appswap;

#
# See module/appswap.m.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "readdir.m";
	readdir: Readdir;
include "appswap.m";

init(): string
{
	sys = load Sys Sys->PATH;
	readdir = load Readdir Readdir->PATH;
	if(readdir == nil)
		return sys->sprint("cannot load %s: %r", Readdir->PATH);
	return nil;
}

begin(top, name: string): (string, string)
{
	if(len name > MAXNAME)
		return (nil, "app name too long");
	settle(top);
	dir := top+"/"+name+".new";
	if(!rmtree(dir))
		return (nil, sys->sprint("cannot clear %s: %r", dir));
	if(sys->create(dir, Sys->OREAD, Sys->DMDIR|8r755) == nil)
		return (nil, sys->sprint("cannot make %s: %r", dir));
	return (dir, nil);
}

abandon(top, name: string)
{
	rmtree(top+"/"+name+".new");
}

commit(top, name: string): string
{
	dir := top+"/"+name;
	if(!whole(dir+".new"))
		return "the new version is not whole";
	rmtree(dir+".old");
	old := exists(dir);
	if(old && !rename(dir, name+".old"))
		return sys->sprint("cannot move the old version: %r");
	if(!rename(dir+".new", name)){
		e := sys->sprint("cannot put the new version in place: %r");
		if(old)
			rename(dir+".old", name);
		return e;
	}
	if(old)
		rmtree(dir+".old");
	return nil;
}

remove(top, name: string): string
{
	dir := top+"/"+name;
	rmtree(dir+".rm");
	if(!rename(dir, name+".rm") || !rmtree(dir+".rm"))
		return sys->sprint("cannot remove %s: %r", name);
	return nil;
}

settle(top: string)
{
	(d, n) := readdir->init(top, Readdir->NAME);
	# the new versions first: they decide what becomes of the old ones
	for(i := 0; i < n; i++){
		(name, suf) := suffix(d[i].name);
		if(suf == ".new"){
			if(!whole(top+"/"+d[i].name))
				rmtree(top+"/"+d[i].name);
			else if((e := commit(top, name)) != nil)
				sys->fprint(sys->fildes(2), "apps: %s: %s\n", name, e);
			else
				sys->print("apps: finished installing %s\n", name);
		}
	}
	for(i = 0; i < n; i++){
		(name, suf) := suffix(d[i].name);
		dir := top+"/"+d[i].name;
		if(suf == ".rm" || suf == ".old" && exists(top+"/"+name))
			rmtree(dir);
		else if(suf == ".old")
			rename(dir, name);
	}
}

whole(dir: string): int
{
	fd := sys->open(dir+"/app", Sys->OREAD);
	if(fd == nil)
		return 0;
	b := array[4096] of byte;
	n := 0;
	while(n < len b && (m := sys->read(fd, b[n:], len b - n)) > 0)
		n += m;
	return n > 0 && b[n-1] == byte '\n';
}

suffix(s: string): (string, string)
{
	for(i := 1; i < len s; i++)
		if(s[i] == '.')
			return (s[0:i], s[i:]);
	return (s, nil);
}

exists(f: string): int
{
	(ok, nil) := sys->stat(f);
	return ok >= 0;
}

rename(f, name: string): int
{
	d := sys->nulldir;
	d.name = name;
	return sys->wstat(f, d) >= 0;
}

rmtree(d: string): int
{
	(ok, st) := sys->stat(d);
	if(ok < 0)
		return 1;
	if(st.mode & Sys->DMDIR){
		(e, n) := readdir->init(d, Readdir->NONE);
		for(i := 0; i < n; i++)
			rmtree(d+"/"+e[i].name);
	}
	return sys->remove(d) >= 0;
}
