implement Wmstart;

#
# The Sticky's init: the window system is home.  The kernel loads this
# module first (INITMOD, os/esp32s3/main.c) with no arguments; it
#
#   1. applies the screen scale kept in /data/scale (/dev/epdctl takes it
#      only before the screen is attached, so it has to be the first
#      thing anyone does with the display);
#   2. applies the theme kept in /data/theme (module/theme.m): the Tk
#      colours go to /dev/theme before the first toplevel exists;
#   3. binds /data/timezone (the path of a zone file, picked in Virgil)
#      over /locale/timezone, where Daytime looks;
#   4. when there is a network card (/net/ether0: the WiFi station, or
#      QEMU's ethernet), starts ndb/dns and ndb/cs, so names resolve in
#      every window, and brings the IP address up with ip/dhcp in the
#      background (it retries until the link answers, and renews); a
#      WiFi radio that is not joined tries the known networks
#      (lib/wifinet, /data/wifinets);
#   5. mounts a microSD card formatted for apps (kfs) on /n/sd
#      (module/sdcard.m): here, because wm and its clients fork the
#      namespace, so only a mount made before wm reaches every window;
#   6. runs wm with the toolbar as its first client (wm.b only starts a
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

Wmstart: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

defaultclient := "/dis/wm/toolbar.dis";
ScaleFile: con "/data/scale";
EpdCtl: con "/dev/epdctl";
TzFile: con "/data/timezone";
TzLocale: con "/locale/timezone";

init(ctxt: ref Draw->Context, argv: list of string)
{
	client := defaultclient;
	if(argv != nil && tl argv != nil)
		client = hd tl argv;

	sys = load Sys Sys->PATH;
	setscale();
	settheme();
	settimezone();
	netstart();
	sdmount();

	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmstart: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmstart: wm + %s\n", client);
	wm->init(ctxt, "wm" :: client :: nil);
}

setscale()
{
	fd := sys->open(ScaleFile, Sys->OREAD);
	if(fd == nil)
		return;
	buf := array[8] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return;
	v := string buf[0:n];
	while(v != nil && (v[len v-1] == '\n' || v[len v-1] == ' '))
		v = v[0:len v-1];
	if(v != "1" && v != "2")
		return;
	ctl := sys->open(EpdCtl, Sys->OWRITE);
	if(ctl != nil && sys->fprint(ctl, "scale %s", v) < 0)
		sys->print("wmstart: scale %s: %r\n", v);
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

# Daytime reads /locale/timezone; the root image has UTC there.  Virgil
# rewrites /data/timezone, so the file must exist (and be bound) from the
# first boot on for a later pick to reach the windows already open.
settimezone()
{
	(ok, nil) := sys->stat(TzFile);
	if(ok < 0){
		fd := sys->create(TzFile, Sys->OWRITE, 8r666);
		if(fd == nil)
			return;		# no /data: stay on UTC
		sys->fprint(fd, "/locale/UTC\n");
		fd = nil;
	}
	if(sys->bind(TzFile, TzLocale, Sys->MREPL) < 0)
		sys->print("wmstart: bind %s: %r\n", TzFile);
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

# A WiFi radio that did not join the network of /data/wifi at boot (out
# of range, or none yet) tries the strongest known network in range, and
# again every two minutes while the link stays down.
autojoin()
{
	sys->pctl(Sys->NEWPGRP, nil);
	sys->sleep(20*1000);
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
