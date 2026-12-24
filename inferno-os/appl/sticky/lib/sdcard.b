implement Sdcard;

#
# The microSD card for apps: an Inferno kfs over the whole card,
# mounted on /n/sd (module/sdcard.m).
#
# kfs serves 9P on its fd 0, as under `mount {disk/kfs ...}': here the
# other end of a pipe, which goes to sys->mount.  Its options:
#
#	-A	no access times: a read does not write the card
#	-c	no check at mount.  The Sticky has no clean shutdown, so kfs
#		would find the file system "not ok" on every boot and walk
#		the whole card before serving; its writes are not buffered
#		(the "sync" request does nothing), so after a power cut only
#		an operation caught halfway can be off.
#	-n sd	its request file is /chan/kfs.sd.cmd (`disk/kfscmd -n sd')
#	-p fd	when formatting: the ream's percentage on fd, which
#		Virgil shows while it works
#	-r -b 8192	when formatting: 8 KB blocks.  Reaming writes the free
#		list over the whole card, about 4 bytes for each block, so
#		bigger blocks format a 32 GB card writing 16 MB instead of
#		128 MB at the default 1 KB; the apps are few, large files.
#

include "sys.m";
	sys: Sys;

include "draw.m";

include "sh.m";

include "sdcard.m";

KFS: con "/dis/disk/kfs.dis";
WMAGIC: con "kfs wren device\n";	# at byte 256 of a kfs (kfs.b)

init(): string
{
	sys = load Sys Sys->PATH;
	return nil;
}

state(): (int, string)
{
	if(mounted())
		return (Mounted, size());
	fd := sys->open(DEV, Sys->OREAD);
	if(fd == nil)
		return (Absent, sys->sprint("%r"));
	buf := array[512] of byte;
	if(sys->read(fd, buf, len buf) != len buf)
		return (Absent, sys->sprint("cannot read the card: %r"));
	if(string buf[256:256+len WMAGIC] != WMAGIC)
		return (Foreign, size());
	return (Unmounted, size());
}

mount(): string
{
	if(mounted())
		return nil;
	return kfs("-A" :: "-c" :: "-n" :: "sd" :: DEV :: nil);
}

format(pct: chan of int): string
{
	if(mounted())
		return "the card is in use";
	# kfs reams, then serves on a pipe nobody mounts: it stops when the
	# pipe goes, and the next boot mounts the card
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		return sys->sprint("pipe: %r");
	args := "-A" :: "-n" :: "sdfmt" :: DEV :: nil;
	# kfs -p: the ream's percentage, a line at each step, on a second pipe
	q := array[2] of ref Sys->FD;
	rpid := -1;
	if(pct != nil && sys->pipe(q) >= 0){
		args = "-p" :: string q[1].fd :: args;
		pidc := chan of int;
		spawn progress(q[0], pct, pidc);
		rpid = <-pidc;
		q[0] = nil;
	}
	r := chan of string;
	spawn serve(p[1], "-r" :: "-b" :: "8192" :: args, r);
	p[1] = nil;
	e := <-r;
	# serve's copy of the descriptor table keeps the write end, so the
	# reader never sees the end of the pipe
	if(rpid >= 0)
		kill(rpid);
	return e;
}

progress(fd: ref Sys->FD, pct: chan of int, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	buf := array[64] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0){
		(nil, l) := sys->tokenize(string buf[0:n], "\n");
		last := -1;
		for(; l != nil; l = tl l)
			last = int hd l;
		if(last >= 0)
			pct <-= last;
	}
}

kill(pid: int)
{
	fd := sys->open("#p/"+string pid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}

mounted(): int
{
	(ok, d) := sys->stat(MNT);
	return ok >= 0 && d.dtype == 'M';
}

# the card's size, from /dev/sd0ctl ("type=SDHC blocks=… size=30436MB …")
size(): string
{
	fd := sys->open("/dev/sd0ctl", Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	(nil, l) := sys->tokenize(string buf[0:n], " \t\n");
	for(; l != nil; l = tl l){
		s := hd l;
		if(len s > 7 && s[0:5] == "size=" && s[len s-2:] == "MB"){
			mb := int s[5:len s-2];
			if(mb >= 1000)
				return sys->sprint("%d GB", (mb+500)/1000);
			return sys->sprint("%d MB", mb);
		}
	}
	return nil;
}

kfs(args: list of string): string
{
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		return sys->sprint("pipe: %r");
	r := chan of string;
	spawn serve(p[1], args, r);
	p[1] = nil;
	if((e := <-r) != nil)
		return e;
	if(sys->stat(MNT).t0 < 0)
		sys->create(MNT, Sys->OREAD, Sys->DMDIR|8r755);
	if(sys->mount(p[0], nil, MNT, Sys->MREPL|Sys->MCREATE, nil) < 0)
		return sys->sprint("mount %s: %r", MNT);
	return nil;
}

# kfs's init returns once it serves, or raises "fail:error" after
# printing why on fd 2
serve(fd: ref Sys->FD, args: list of string, r: chan of string)
{
	# only the ones it needs: see runproc in sysupdate.b
	sys->pctl(Sys->NEWFD, 1 :: 2 :: fd.fd :: nil);
	sys->dup(fd.fd, 0);
	fd = nil;
	c := load Command KFS;
	if(c == nil){
		r <-= sys->sprint("cannot load %s: %r", KFS);
		return;
	}
	{
		c->init(nil, "disk/kfs" :: args);
	}exception e{
	"*" =>
		r <-= "kfs: "+e;
		return;
	}
	r <-= nil;
}
