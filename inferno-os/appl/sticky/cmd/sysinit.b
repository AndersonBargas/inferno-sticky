implement Sysinit;

#
# The init: the first Dis module the kernel loads (INITMOD,
# os/esp32s3/main.c).  The kernel only binds the devices and reads no
# configuration; this applies the settings kept in /data/config
# (attrdb(6), docs/settings.md) by writing them to the ctl files, and
# then hands over to the window system, or to sh where there is none.
#
#   1. creates /data/lib/ndb/local (the per-unit network database that
#      /lib/ndb/local reads first) when it is missing;
#   2. lib/sysset's apply(): energy profile and light sleep (/dev/power),
#      screen scale (/dev/epdctl), charger, button tick, UART log, the
#      metric streams (/mnt/streams/ctl) and the time zone;
#   3. binds #i (draw) on /dev: binding it attaches the screen, and the
#      scale can only change before that, so it comes after 2;
#   4. runs /dis/wm/wmstart.dis, or /dis/sh.dis when the image has no
#      window system (the DevKitC), with the same arguments.
#
# A safe boot (the kernel crashed several times in a row, /dev/health,
# docs/health.md) skips 2: a setting may be what brings it down.
#
#   sysinit [module [args...]]	another module than wmstart for 4
#
include "sys.m";
	sys: Sys;

include "draw.m";

include "sysset.m";

Sysinit: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Command: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Ndblocal: con "/data/lib/ndb/local";
Wmstart: con "/dis/wm/wmstart.dis";
Sh: con "/dis/sh.dis";

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;

	ndblocal();
	if(safeboot())
		sys->print("sysinit: safe boot: /data/config not applied\n");
	else
		settings();
	if(exists("#i") && sys->bind("#i", "/dev", Sys->MAFTER) < 0)
		sys->print("sysinit: bind #i /dev: %r\n");

	next := Wmstart;
	nargv := "wmstart" :: nil;
	if(argv != nil && tl argv != nil){
		next = hd tl argv;
		nargv = tl argv;
	}else if(!exists(Wmstart)){
		next = Sh;
		nargv = "sh" :: nil;
	}
	c := load Command next;
	if(c == nil){
		sys->print("sysinit: cannot load %s: %r; running sh\n", next);
		c = load Command Sh;
		nargv = "sh" :: nil;
		if(c == nil){
			sys->print("sysinit: cannot load %s: %r\n", Sh);
			return;
		}
	}
	c->init(ctxt, nargv);
}

# in a block of its own, so sysset and attrdb can go once it is done
settings()
{
	ss := load Sysset Sysset->PATH;
	if(ss == nil){
		sys->print("sysinit: cannot load %s: %r; no settings applied\n", Sysset->PATH);
		return;
	}
	ss->init();
	if((e := ss->apply()) != nil)
		sys->print("sysinit: %s", e);
	else
		sys->print("sysinit: %s applied\n", Sysset->Config);
}

ndblocal()
{
	if(exists(Ndblocal) || !exists("/data"))
		return;
	sys->create("/data/lib", Sys->OREAD, Sys->DMDIR|8r775);
	sys->create("/data/lib/ndb", Sys->OREAD, Sys->DMDIR|8r775);
	fd := sys->create(Ndblocal, Sys->OWRITE, 8r664);
	if(fd == nil){
		sys->print("sysinit: cannot create %s: %r\n", Ndblocal);
		return;
	}
	sys->fprint(fd, "# %s -- this unit's network settings (ndb(6), attrdb)\n", Ndblocal);
	sys->fprint(fd, "# /lib/ndb/local reads this file first: what is here wins.\n");
}

# the kernel says boot=safe or boot=normal first thing
safeboot(): int
{
	fd := sys->open("/dev/health", Sys->OREAD);
	if(fd == nil)
		return 0;
	b := array[9] of byte;
	n := sys->read(fd, b, len b);
	return n == len b && string b == "boot=safe";
}

exists(f: string): int
{
	(ok, nil) := sys->stat(f);
	return ok >= 0;
}
