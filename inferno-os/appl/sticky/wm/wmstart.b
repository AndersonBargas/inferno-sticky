implement Wmstart;

#
# The Sticky's window system start.  sysinit (the kernel's first module)
# has already applied the settings of /data/config, the screen scale
# and the time zone among them, and bound #i; this
#
#   1. applies the theme (theme= in /data/config, module/theme.m): the
#      Tk colours go to /dev/theme before the first toplevel exists;
#   2. when there is a network card (/net/ether0: the WiFi station, or
#      QEMU's ethernet), starts ndb/dns and ndb/cs, so names resolve in
#      every window, and brings the IP address up with ip/dhcp in the
#      background (it retries until the link answers, and renews); a
#      WiFi radio joins the strongest known network in range
#      (lib/wifinet, /data/wifinets): the kernel joins nothing by itself;
#      timesync sets the clock from an NTP server once there is an
#      address, and again every ntpsync= (appl/sticky/cmd/timesync.b);
#   3. mounts a microSD card formatted for apps (kfs) on /n/sd
#      (module/sdcard.m): here, because wm and its clients fork the
#      namespace, so only a mount made before wm reaches every window;
#      Then it settles app installations a power loss cut
#      (module/appswap.m);
#   4. runs wm with the toolbar as its first client (wm.b only starts a
#      client when it gets an argv, which the kernel does not give).
#
# Everything before wm runs in the namespace wm and its clients inherit:
# dns and cs bind their files into /net here, before wm forks it.
#
# An argument picks another first client without rebuilding the image:
#
#   wmstart.dis /dis/wm/about-orig.dis
#
include "sys.m";
	sys: Sys;

include "draw.m";
	Context: import Draw;

include "sh.m";

include "wm.m";
	wm: Wm;

include "theme.m";
	theme: Theme;

include "wifinet.m";
	wifinet: Wifinet;

include "sdcard.m";

include "appswap.m";

Wmstart: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

defaultclient := "/dis/wm/toolbar.dis";

init(ctxt: ref Draw->Context, argv: list of string)
{
	client := defaultclient;
	if(argv != nil && tl argv != nil)
		client = hd tl argv;

	sys = load Sys Sys->PATH;
	settheme();
	netstart();
	sdmount();
	settleapps();
	# the services set to start at boot (module/services.m); after the
	# card, where their packages may live.  Those that need the network
	# wait for it in the background.  Not in a safe boot (docs/health.md).
	if(safeboot())
		sys->print("wmstart: safe boot: no services\n");
	else
		run("/dis/service.dis", "service" :: "boot" :: nil);

	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmstart: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmstart: wm + %s\n", client);
	wm->init(ctxt, "wm" :: client :: nil);
}

# the kernel crashed several times in a row: /dev/health starts with boot=safe
safeboot(): int
{
	fd := sys->open("/dev/health", Sys->OREAD);
	if(fd == nil)
		return 0;
	b := array[9] of byte;
	n := sys->read(fd, b, len b);
	return n == len b && string b == "boot=safe";
}

settheme()
{
	theme = load Theme Theme->PATH;
	if(theme == nil){
		sys->print("wmstart: cannot load %s: %r\n", Theme->PATH);
		return;
	}
	theme->init();
	c := theme->current();
	if((e := theme->apply(c)) != nil)
		sys->print("wmstart: theme: %s\n", e);
	else
		sys->print("wmstart: theme %s\n", c.name);
}

netstart()
{
	(ok, nil) := sys->stat("/net/ether0");
	if(ok < 0)
		return;
	# dns before cs: cs asks dns for names outside /lib/ndb.  Both bind
	# their file into /net and return; dns reads the servers ip/dhcp
	# writes to /net/ndb when it needs them.
	run("/dis/ndb/dns.dis", "ndb/dns" :: nil);
	run("/dis/ndb/cs.dis", "ndb/cs" :: nil);
	# the wall clock from the network: timesync starts its service
	# (/chan/timesync) and returns; the service syncs once the card has
	# an address and then sleeps until the next one (ntpsync=)
	run("/dis/timesync.dis", "timesync" :: nil);
	wifinet = load Wifinet Wifinet->PATH;
	if(wifinet == nil){
		sys->print("wmstart: cannot load %s: %r\n", Wifinet->PATH);
		return;
	}
	wifinet->init();
	sys->print("wmstart: net: dhcp\n");
	wifinet->dhcp();
	if(wifinet->present())
		spawn autojoin();
}

# finish or undo an app installation that a power loss cut
settleapps()
{
	swap := load Appswap Appswap->PATH;
	if(swap == nil || swap->init() != nil)
		return;
	swap->settle("/n/sd/apps");
	swap->settle("/data/apps");
}

sdmount()
{
	sd := load Sdcard Sdcard->PATH;
	if(sd == nil)
		return;
	sd->init();
	(st, info) := sd->state();
	case st {
	Sdcard->Unmounted =>
		if((e := sd->mount()) != nil)
			sys->print("wmstart: microSD: %s\n", e);
		else
			sys->print("wmstart: microSD (%s) on %s\n", info, Sdcard->MNT);
	Sdcard->Foreign =>
		sys->print("wmstart: microSD (%s) is not kfs: not mounted\n", info);
	}
}

run(path: string, argv: list of string)
{
	done := chan of int;
	spawn runner(path, argv, done);
	<-done;
}

runner(path: string, argv: list of string, done: chan of int)
{
	{
		c := load Command path;
		if(c == nil)
			sys->print("wmstart: cannot load %s: %r\n", path);
		else
			c->init(nil, argv);
	}exception e{
	"*" =>
		sys->print("wmstart: %s: %s\n", hd argv, e);
	}
	done <-= 1;
}

# A WiFi radio tries the strongest known network in range at boot, and
# again every two minutes while the link stays down.
autojoin()
{
	sys->pctl(Sys->NEWPGRP, nil);
	for(;;){
		(up, nil, nil) := wifinet->status();
		if(!up){
			e := wifinet->autojoin();
			if(e != nil)
				sys->print("wmstart: wifi: %s\n", e);
		}
		sys->sleep(120*1000);
	}
}
