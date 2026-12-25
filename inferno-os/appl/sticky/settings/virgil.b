implement Virgil;

#
# wm/virgil -- the Sticky's control panel.
#
# Virgil is Dante's guide through the Inferno; here he guides you
# through the device's settings.  It is made for a finger on a small
# e-ink panel:
#
#   - the home page is a grid of big tiles, one per setting, each with
#     its name and what it is set to now;
#   - a tile opens the setting's own page: a list of tall rows, one per
#     choice, with a radio mark on the one in use;
#   - when a page holds more than fits, a swipe up or down turns its
#     pages, and so do the arrows in the header, which also say where you
#     are (no scrolling: every move is one e-ink update, never a smear);
#   - nothing is squeezed to fit: a new setting is one more tile, and
#     the home page grows a second page when it needs one.
#
# Everything scales with the screen: at 1x (800x480) the targets and the
# fonts are twice the size of 2x (400x240), so a tile is about the same
# size under the finger either way.
#
# Settings, and the files under them (module/sysset.m, module/theme.m):
#
#   Theme      Paradiso, Purgatorio, Inferno  theme=, at the restart
#   Scale      2x large, 1x small            scale=, at the restart
#   Power      Saver, Balanced, Performance  /dev/power and power=
#   Charger    On, Off                       /dev/charge and charge=
#   Sound      On, Off (the tick)            /dev/buttonsctl and sound=
#   Time zone  by region, then place         timezone= (a zone file path;
#              sysinit binds /tmp/timezone over /locale/timezone, so the
#              clock follows at once)
#   Clock      the time from the network (NTP): now, and how often
#              /chan/timesync and ntpsync= (the timesync service)
#   Wallpaper  none, or a picture (PNG, JPEG, GIF, .bit)  wallpaper=;
#              the wm shows it at once (module/wallpaper.m)
#   Sleep screen  Light, Dark            sleepscreen= (none: light);
#              wm/power reads it at each sleep
#   (the settings are attrdb pairs in /data/config, through lib/sysset)
#   Board      sensors live (battery, current, climate, motion, sound),
#              processor, memory, system, network, screen
#   Updates    the system over the air: the newest GitHub release into
#              the other A/B slot, then a trial boot to keep or undo
#              (module/sysupdate.m, docs/ota.md)
#   Apps       installed apps (open, remove) and the catalog to get
#              more from (/data/apps)
#   Services   the background services installed from the catalog
#              (module/services.m): start, stop, start at boot, and the
#              settings each one declares (service= in /data/config)
#
# The theme and the scale are taken when the screen is set up, so they
# wait for "Restart now", which then shows as a tile of its own.  The
# tray on the toolbar opens Virgil; a second start only brings the open
# window to the front (/chan/virgil).
#
# The panel redraws only after a tap, and once a minute when what it
# shows changed under it: every redraw is an e-ink update.  The Board
# page is the exception: it shows the sensors live, once a second.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Image, Point, Rect: import draw;

include "tk.m";
	tk: Tk;

include "tkclient.m";
	tkclient: Tkclient;
include "titlebar.m";
	titlebar: Titlebar;
include "pageui.m";
	pageui: Pageui;

include "daytime.m";
	daytime: Daytime;

include "sysset.m";
	ss: Sysset;

include "theme.m";
	theme: Theme;

include "wifinet.m";
	wifi: Wifinet;
	Ap, Net: import wifi;

include "sysupdate.m";
	upd: Sysupdate;
	Release, App: import upd;

include "services.m";
	svc: Services;
	Service: import svc;

include "sh.m";

include "math.m";
	math: Math;

include "sdcard.m";
	sd: Sdcard;

include "wallpaper.m";
	wp: Wallpaper;
	Pic: import wp;

Virgil: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# one tile or row
Item: adt {
	title:	string;
	sub:	string;		# second line, or nil
	cmd:	string;		# sent on a tap; nil: shows only
	mark:	int;		# None, Choice, Chosen or More
	inv:	int;		# drawn in reverse (an action: Restart now)
};
None, Choice, Chosen, More: con iota-1;

# a zone of /locale/zones
Zone: adt {
	region:	string;
	file:	string;
	label:	string;
};

t: ref Tk->Toplevel;
drawctxt: ref Draw->Context;
aps: array of ref Ap;		# the last scan, as shown
nets: array of ref Net;		# the known networks, as shown
passfor: ref Ap;		# the network the password page is for
showpass := 0;

# updates and apps: the network work runs in a worker, the header says
# what it is doing
busy := "";			# what the worker does, or ""
workpid := 0;			# the worker
workgen := 0;			# bumped by each start and cancel: a late answer is dropped
progc: chan of string;		# its steps, for the header
donec: chan of (string, string);	# (what, error) when it ends
rel: ref Release;		# the newest release, once checked
relerr := "";			# why the check failed
cat: array of ref App;		# the catalog, as shown
caterr := "";

# wm/keyboard, started for the password
Kbd: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};
profiles := array[] of {"saver", "balanced", "performance"};
plabels := array[] of {"Saver", "Balanced", "Performance"};
themes: array of string;
zones: array of Zone;
regions: list of string;

page := "home";		# the page shown
first := 0;		# its first item (paging)
pendscale := 0;		# scale picked but not applied yet
pendtheme := "";	# theme picked but not applied yet
laststate := "";	# what render() last drew
msg := "";		# the last error, shown once in the header
drawn := 0;		# .p exists
# What render() last built: the page's shape (everything but the items'
# second lines) and those second lines.  A redraw of the same shape, the
# Board page once a second, only changes the labels that changed instead
# of building the page again (see render).
lastshape := "";
lastsubs: array of string;
pressx, pressy: int;	# where the finger went down
pressing := 0;
total := 0;		# the items of the page drawn, how many show,
shown := 0;		# and how many a row holds
step := 1;
settlec: chan of int;	# the scroll bar came to rest: draw the rows
moves := 0;		# how many times it has moved
settling := 0;
boxed := 0;		# the message box is up
lasthead := "";		# what the page line and the scroll bar show
onscreen := 1;		# the window is on the screen, not hidden in the task list

# The Board page shows the sensors live: it reads them once a second
# while it is open (sens), and the microphone's level comes from a
# process of its own (micproc), since a read of /dev/mic blocks.
Sens: adt {
	battery:	string;	# /dev/battery, key=value
	th:	string;		# /dev/th: "23.5 48.2"
	imu:	string;		# /dev/imu: ax ay az (g) gx gy gz (dps)
	rtc:	string;		# /dev/rtc
	mem:	string;		# /dev/memstat
};
sens: ref Sens;
pics: array of ref Pic;		# the pictures, as shown
micdb := "";			# "42 dB below full scale", "" before the first reading
micrun := 0;			# micproc is running

u := 1;			# 2 at the 1x scale (800x480)
W, H: int;		# window size
paper := "white";
ink := "black";
TITLE, SMALL: string;	# fonts

ZoneList: con "/locale/zones";
ClockMin: con 1577836800;	# below 2020-01-01 there is no wall time
Bar: con 32;			# wm's toolbar

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "virgil: no window context\n");
		raise "fail:bad context";
	}
	# "wm/virgil trial" (lib/wmsetup, at every boot): only when this
	# boot is a trial after an update, to keep or undo it
	trial := argv != nil && tl argv != nil && hd tl argv == "trial";
	if(trial && !ontrial())
		return;
	# one Virgil: a second start brings the first to the front
	if((fd := sys->open("/chan/virgil", Sys->OWRITE)) != nil){
		if(argv != nil && tl argv != nil && hd tl argv == "apps")
			sys->fprint(fd, "apps");
		else if(argv != nil && tl argv != nil && hd tl argv == "svc" && tl tl argv != nil)
			sys->fprint(fd, "svc %s", hd tl tl argv);
		else
			sys->fprint(fd, "raise");
		return;
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	ss = load Sysset Sysset->PATH;
	theme = load Theme Theme->PATH;
	daytime = load Daytime Daytime->PATH;
	wifi = load Wifinet Wifinet->PATH;
	if(wifi != nil)
		wifi->init();
	upd = load Sysupdate Sysupdate->PATH;
	if(upd != nil && upd->init() != nil)
		upd = nil;
	svc = load Services Services->PATH;
	if(svc != nil && svc->init() != nil)
		svc = nil;
	progc = chan of string;
	donec = chan of (string, string);
	wp = load Wallpaper Wallpaper->PATH;
	if(wp != nil)
		wp->init();
	sd = load Sdcard Sdcard->PATH;
	if(sd != nil)
		sd->init();
	drawctxt = ctxt;
	if(tk == nil || tkclient == nil || ss == nil || theme == nil){
		sys->fprint(sys->fildes(2), "virgil: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	ss->init();
	theme->init();
	tkclient->init();
	titlebar = load Titlebar Titlebar->PATH;
	if(titlebar == nil){
		sys->fprint(sys->fildes(2), "virgil: cannot load %s: %r\n", Titlebar->PATH);
		raise "fail:bad module";
	}
	titlebar->init();
	pageui = load Pageui Pageui->PATH;
	if(pageui == nil){
		sys->fprint(sys->fildes(2), "virgil: cannot load %s: %r\n", Pageui->PATH);
		raise "fail:bad module";
	}
	sys->pctl(Sys->NEWPGRP, nil);
	vctl := sys->file2chan("/chan", "virgil");

	nl := theme->names();
	themes = array[len nl] of string;
	for(i := 0; nl != nil; nl = tl nl)
		themes[i++] = hd nl;
	readzones();

	wmctl: chan of string;
	(t, wmctl) = tkclient->toplevel(ctxt, "", "Virgil", Tkclient->Hide);
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	settlec = chan of int;

	# the whole screen above the wm bar
	r := t.screenr;
	if(r.dx() >= 600)
		u = 2;
	W = r.dx();
	H = r.dy() - Bar;
	if(u == 1){
		TITLE = "/fonts/lucidasans/boldlatin1.8.font";
		SMALL = "/fonts/lucidasans/latin1.7.font";
	}else{
		TITLE = "/fonts/lucidasans/boldlatin1.13.font";
		SMALL = "/fonts/lucidasans/latin1.10.font";
	}
	pageui->init(TITLE);
	# before the size: the bar is packed already and would set its own
	tkcmd("pack propagate . 0");
	tkcmd(". configure -width "+string (W-2)+" -height "+string (H-2)+
		" -x "+string r.min.x+" -y "+string r.min.y);
	tkcmd("label .probe");
	paper = colour(tkcmd(".probe cget -bg"), "white");
	ink = colour(tkcmd(".probe cget -fg"), "black");
	tkcmd("destroy .probe");
	glyphs(t.display);

	# "wm/virgil update" opens on that page, and so does a trial boot
	if(argv != nil && tl argv != nil && (hd tl argv == "update" || trial) && upd != nil)
		page = "update";
	render();
	tkclient->onscreen(t, "exact");
	tkclient->startinput(t, "kbd"::"ptr"::nil);
	sys->print("virgil: %dx%d u=%d\n", W, H, u);
	# "wm/virgil apps" (the start menu's Apps > Get apps...) opens the catalog
	if(argv != nil && tl argv != nil && hd tl argv == "apps" && upd != nil)
		docmd("go appcat");
	# "wm/virgil svc name" (what opening a service's app runs): its page
	if(argv != nil && tl argv != nil && hd tl argv == "svc" && tl tl argv != nil && svc != nil)
		docmd("go svc "+hd tl tl argv);

	tick := chan of int;
	spawn ticker(tick, 60*1000);
	fast := chan of int;
	spawn boardticker(fast);

	dummy := chan of (int, array of byte, int, Sys->Rwrite);
	vw := dummy;
	if(vctl != nil)
		vw = vctl.write;
	for(;;) alt {
	s := <-t.ctxt.kbd =>
		tk->keyboard(t, s);
	s := <-t.ctxt.ptr =>
		tk->pointer(t, *s);
	s := <-t.ctxt.ctl or
	s = <-t.wreq or
	s = <-wmctl =>
		if(s == "exit")
			docmd("close");
		# hidden in the task list: the Board's sensors and microphone
		# stop until it comes back (see onscreen)
		if(s == "task" || (len s > 5 && s[0:5] == "task "))
			hidden(1);
		tkclient->wmctl(t, s);
		if(s == "untask")
			hidden(0);
	(nil, data, nil, wc) := <-vw =>
		if(wc == nil)
			break;
		wc <-= (len data, nil);
		tkclient->wmctl(t, "untask");
		hidden(0);
		tkclient->wmctl(t, "raise");
		tkclient->wmctl(t, "kbdfocus 1");
		req := string data;
		while(len req > 0 && req[len req-1] == '\n')
			req = req[0:len req-1];
		if(req == "apps" && busy == "" && !typing() && upd != nil)
			docmd("go appcat");
		else if(len req > 4 && req[0:4] == "svc " && busy == "" && !typing() && svc != nil)
			docmd("go "+req);
		else if(scripted(req) && !typing())
{
			msg = "";	# a script does not read the box
			docmd(req);
		}
	<-tick =>
		# never under a password being typed
		if(!typing() && busy == "" && statekey() != laststate)
			render();
	<-fast =>
		# the Board page: the sensors, live
		# (never under a finger: a redraw in the middle of a swipe
		# would destroy the row that holds the press)
		if(page == "about" && onscreen && !pressing){
			sens = readsens();
			if(statekey() != laststate)
				render();
		}
	c := <-cmd =>
		docmd(c);
	<-settlec =>
		settling = 0;
		render();
	s := <-progc =>
		header(s);
	(what, e) := <-donec =>
		workdone(what, e);
	}
}

hidden(on: int)
{
	onscreen = !on;
	pageui->hide(t, on);
}

# What a script may ask through /chan/virgil besides "raise" and "apps":
# the moves of a finger that change no setting but the wallpaper, so
# that a test can walk the pages without knowing where the tiles are
# (scripts/soak-qemu.py):  echo go about > /chan/virgil
scripted(c: string): int
{
	(what, nil) := split(c);
	case what {
	"go" or "back" or "up" or "down" or "close" or "wall" =>
		return 1;
	}
	return 0;
}

colour(s, def: string): string
{
	if(s == nil || s[0] == '!')
		return def;
	return s;
}

# once a second while the Board page is open, idle otherwise
boardticker(c: chan of int)
{
	for(;;){
		if(page == "about" && onscreen){
			sys->sleep(1000);
			c <-= 1;
		}else
			sys->sleep(5000);
	}
}

ticker(c: chan of int, ms: int)
{
	for(;;){
		sys->sleep(ms);
		c <-= 1;
	}
}

#
# Pages
#

# title, parent page (nil: none), items, laid out as a grid
pageitems(p: string): (string, string, array of ref Item, int)
{
	(what, arg) := split(p);
	case what {
	"home" =>
		return ("Settings", nil, homeitems(), 1);
	"theme" =>
		return ("Theme", "home", themeitems(), 0);
	"scale" =>
		return ("Scale", "home", scaleitems(), 0);
	"power" =>
		return ("Power", "home", poweritems(), 0);
	"charge" =>
		v := ss->charge();
		if(v < 0)
			return ("Charger", "home", array[] of {
				ref Item("No charger", "This board has no charger control", nil, None, 0)}, 0);
		return ("Charger", "home", array[] of {
			ref Item("On", "Charges the battery from USB", "charge on", mark(v == 1), 0),
			ref Item("Off", "Runs from USB, the battery rests", "charge off", mark(v == 0), 0)}, 0);
	"sound" =>
		v := ss->sound();
		if(v < 0)
			return ("Sound", "home", array[] of {
				ref Item("No buzzer", "This board cannot tick", nil, None, 0)}, 0);
		return ("Sound", "home", array[] of {
			ref Item("On", "A short tick on each key and button", "sound on", mark(v == 1), 0),
			ref Item("Off", "Silent", "sound off", mark(v == 0), 0)}, 0);
	"zone" =>
		return ("Time zone", "home", regionitems(), 0);
	"zr" =>
		return (arg, "zone", zoneitems(arg), 0);
	"clock" =>
		return ("Clock", "home", clockitems(), 0);
	"about" =>
		return ("Board", "home", aboutitems(), 0);
	"update" =>
		return ("Updates", "home", updateitems(), 0);
	"apps" =>
		return ("Apps", "home", appsitems(), 0);
	"app" =>
		return appitems(arg);
	"appcat" =>
		return ("Get apps", "apps", catitems(), 0);
	"sd" =>
		return ("microSD card", "apps", sditems(), 0);
	"sdfmt" =>
		return ("Format the card", "sd", array[] of {
			ref Item("Everything on the card is erased", "It becomes an Inferno (kfs) card: a computer will not read it", nil, None, 0),
			ref Item("Erase and format", "Can take minutes on a big card, then a restart", "sdformat", None, 1)}, 0);
	"capp" =>
		return capppage(int arg);
	"wall" =>
		return ("Wallpaper", "home", wallitems(), 0);
	"sleepscr" =>
		dark := sleepdark();
		return ("Sleep screen", "home", array[] of {
			ref Item("Light", "Ink on paper, the default", "sleepscr light", mark(!dark), 0),
			ref Item("Dark", "Paper on ink", "sleepscr dark", mark(dark), 0)}, 0);
	"wifi" =>
		return ("Wi-Fi", "home", wifiitems(), 0);
	"bt" =>
		return ("Bluetooth", "home", btitems(), 0);
	"bscan" =>
		return ("Devices in range", "bt", bscanitems(), 0);
	"bdev" =>
		i := int arg;
		if(i < 0 || i >= len bdevs)
			return ("Devices in range", "bt", bscanitems(), 0);
		return (bdevs[i].label(), "bscan", bdevitems(i), 0);
	"wscan" =>
		return ("Networks in range", "wifi", scanitems(), 0);
	"wknown" =>
		return ("Known networks", "wifi", knownitems(), 0);
	"wnet" =>
		i := int arg;
		if(i < 0 || i >= len nets)
			return ("Known networks", "wifi", knownitems(), 0);
		return (nets[i].essid, "wknown", array[] of {
			ref Item("Connect", "Join this network now", "wjoin "+arg, None, 0),
			ref Item("Forget", "Remove it and its password", "wforget "+arg, None, 0)}, 0);
	"wpass" =>
		return ("Password", "wscan", nil, 0);
	"svcs" =>
		return ("Services", "home", svcsitems(), 0);
	"svc" =>
		return svcpage(arg);
	"sfield" =>
		(sn, fname) := split(arg);
		return (fieldlabel(sn, fname), "svc "+sn, nil, 0);
	}
	return ("Settings", nil, homeitems(), 1);
}

# sleepscreen=dark in /data/config (wm/power reads it)
sleepdark(): int
{
	return ss->get("sleepscreen") == "dark";
}

mark(on: int): int
{
	if(on)
		return Chosen;
	return Choice;
}

homeitems(): array of ref Item
{
	l: list of ref Item;
	if(wifi != nil && wifi->present())
		l = ref Item("Wi-Fi", wifivalue(), "go wifi", None, 0) :: l;
	l = ref Item("Bluetooth", btvalue(), "go bt", None, 0) :: l;
	tv := theme->get(showntheme()).label;
	if(pendtheme != "")
		tv += ", after restart";
	l = ref Item("Theme", tv, "go theme", None, 0) :: l;

	sv := "Large (2×)";
	if(shownscale() == 1)
		sv = "Small (1×)";
	if(pendscale != 0)
		sv += ", after restart";
	l = ref Item("Scale", sv, "go scale", None, 0) :: l;

	pw := ss->power();
	pv := "unknown";
	if(pw != nil)
		for(i := 0; i < len profiles; i++)
			if(profiles[i] == pw.profile)
				pv = plabels[i];
	l = ref Item("Power", pv, "go power", None, 0) :: l;
	l = ref Item("Charger", onoff(ss->charge()), "go charge", None, 0) :: l;
	l = ref Item("Sound", onoff(ss->sound()), "go sound", None, 0) :: l;
	l = ref Item("Time zone", zonelabel(curzone()), "go zone", None, 0) :: l;
	l = ref Item("Clock", clockvalue(), "go clock", None, 0) :: l;

	av := "";
	b := ss->battery();
	if(b != nil)
		av = "Battery "+firstword(b);
	else if(pw != nil)
		av = "Up "+ss->uptime(pw.uptime);
	if(wp != nil){
		wv := "None";
		if((sp := wp->saved()) != nil)
			wv = wp->label(sp);
		l = ref Item("Wallpaper", wv, "go wall", None, 0) :: l;
	}
	sv = "Light";
	if(sleepdark())
		sv = "Dark";
	l = ref Item("Sleep screen", sv, "go sleepscr", None, 0) :: l;
	l = ref Item("Board", av, "go about", None, 0) :: l;
	if(upd != nil){
		(uv, inv) := updatevalue();
		l = ref Item("Updates", uv, "go update", None, inv) :: l;
		l = ref Item("Apps", appsvalue(), "go apps", None, 0) :: l;
	}
	if(svc != nil)
		l = ref Item("Services", svcsvalue(), "go svcs", None, 0) :: l;
	if(pending() != "")
		l = ref Item("Restart now", pending(), "restart", None, 1) :: l;
	return rev(l);
}

#
# Bluetooth LE (docs/ble.md).  The kernel has the controller (/dev/hci,
# off at boot); blefs is the host and serves /n/ble.  On starts blefs,
# Off unmounts it.  The controller itself has no way back to off: its
# radio rests again at the next restart.
#

BleMnt: con "/n/ble";

Bdev: adt {
	addr:	string;
	atype:	string;		# public or random
	rssi:	int;
	name:	string;		# nil: it advertises none

	label:	fn(d: self ref Bdev): string;
};
bdevs: array of ref Bdev;	# the last scan, as shown

Bdev.label(d: self ref Bdev): string
{
	if(d.name != nil)
		return d.name;
	return d.addr;
}

# the HCI file: the controller's, or the one of a running blesim
bthci(): string
{
	if(sys->stat("/dev/hcictl").t0 >= 0)
		return "/dev/hci";
	if(sys->stat("/chan/hcisim").t0 >= 0)
		return "/chan/hcisim";
	return nil;
}

btpresent(): int
{
	return bthci() != nil || bton();
}

bton(): int
{
	return readfile(BleMnt+"/ctl") != nil;
}

# a line of /n/ble/ctl that starts with the word w: the rest of it
btfield(w: string): string
{
	(nil, ll) := sys->tokenize(readfile(BleMnt+"/ctl"), "\n");
	for(; ll != nil; ll = tl ll){
		(a, b) := split(hd ll);
		if(a == w)
			return b;
	}
	return nil;
}

# the state of the link to addr: nil, "discovering" or "ready"
btlink(addr: string): string
{
	(nil, ll) := sys->tokenize(readfile(BleMnt+"/ctl"), "\n");
	for(; ll != nil; ll = tl ll){
		(nil, f) := sys->tokenize(hd ll, " ");
		if(len f >= 6 && hd f == "connected" && hd tl f == addr){
			while(tl f != nil)
				f = tl f;
			return hd f;
		}
	}
	return nil;
}

btlinks(): int
{
	n := 0;
	(nil, ll) := sys->tokenize(readfile(BleMnt+"/ctl"), "\n");
	for(; ll != nil; ll = tl ll)
		if(len hd ll > 10 && (hd ll)[0:10] == "connected ")
			n++;
	return n;
}

# what the controller could not take from the internal RAM (/dev/hcictl,
# "sram 11750/17 pmem 14970/14"): its radio cannot write there
btshort(): int
{
	(nil, ll) := sys->tokenize(readfile("/dev/hcictl"), "\n");
	for(; ll != nil; ll = tl ll){
		(n, f) := sys->tokenize(hd ll, " ");
		if(n >= 4 && hd f == "sram" && hd tl tl f == "pmem")
			return int hd tl tl tl f;
	}
	return 0;
}

btvalue(): string
{
	if(!btpresent())
		return "Not in this image";
	if(!bton())
		return "Off";
	n := btlinks();
	if(n == 1)
		return "On, 1 device";
	if(n > 1)
		return "On, "+string n+" devices";
	return "On";
}

btitems(): array of ref Item
{
	if(!btpresent())
		return array[] of {ref Item("No Bluetooth radio", "This image was built without Bluetooth (BLE=1)", nil, None, 0)};
	if(!bton())
		return array[] of {
			ref Item("Off", "Low Energy only: sensors and remotes, not headphones", nil, None, 0),
			ref Item("Turn on", "Uses the same radio as Wi-Fi", "bton", None, 0)};
	l: list of ref Item;
	sub := "Starting";
	if((a := btfield("addr")) != nil)
		sub = "This Sticky is "+a;
	else if((e := btfield("error")) != nil)
		sub = e;
	l = ref Item("On", sub, nil, None, 0) :: l;
	if((n := btshort()) > 0)
		l = ref Item("Radio memory is short", sys->sprint("%d bytes fell out of the internal RAM: scans will fail. Restart and turn on again", n), nil, None, 1) :: l;
	l = ref Item("Devices in range", "Scan, then tap one to connect", "go bscan", More, 0) :: l;
	for(i := 0; i < len bdevs; i++)
		if((st := btlink(bdevs[i].addr)) != nil)
			l = ref Item(bdevs[i].label(), "Connected  ·  "+st, "go bdev "+string i, More, 0) :: l;
	l = ref Item("Turn off", "The radio rests again after a restart", "btoff", None, 0) :: l;
	return rev(l);
}

bscanitems(): array of ref Item
{
	l: list of ref Item;
	for(i := 0; i < len bdevs; i++){
		d := bdevs[i];
		sub := signal(d.rssi)+sys->sprint(" (%d dBm)", d.rssi);
		if(d.name != nil)
			sub += "  ·  "+d.addr;
		m := None;
		if(btlink(d.addr) != nil)
			m = Chosen;
		l = ref Item(d.label(), sub, "go bdev "+string i, m, 0) :: l;
	}
	if(bdevs == nil)
		l = ref Item("Nothing in range", "Wake the device up, or scan again", nil, None, 0) :: l;
	l = ref Item("Scan again", "Takes a few seconds", "brescan", None, 0) :: l;
	return rev(l);
}

# the well known services, by their 16-bit UUID
svcname(u: string): string
{
	case u {
	"1800" =>	return "Generic access";
	"1801" =>	return "Generic attribute";
	"180a" =>	return "Device information";
	"180d" =>	return "Heart rate";
	"180f" =>	return "Battery";
	"1812" =>	return "Keyboard or mouse (HID)";
	"1816" =>	return "Cycling speed and cadence";
	"181a" =>	return "Environment sensor";
	"181c" =>	return "User data";
	"fe95" =>	return "Xiaomi";
	}
	if(len u > 8)
		return "Service "+u[0:8]+"...";
	return "Service "+u;
}

bdevitems(i: int): array of ref Item
{
	d := bdevs[i];
	st := btlink(d.addr);
	if(st == nil)
		return array[] of {
			ref Item("Not connected", d.addr+"  ·  "+d.atype+" address", nil, None, 0),
			ref Item("Connect", "Reads what the device offers", "bconn "+string i, None, 0)};
	l: list of ref Item;
	sub := "Reading its services";
	if(st == "ready")
		sub = d.addr;
	l = ref Item("Connected", sub, nil, None, 0) :: l;
	dir := BleMnt+"/"+d.addr;
	(nil, ll) := sys->tokenize(readfile(dir+"/ctl"), "\n");
	for(; ll != nil; ll = tl ll){
		(nil, f) := sys->tokenize(hd ll, " ");
		if(len f < 2 || hd f != "service" || (hd ll)[0] == '\t')
			continue;
		uu := hd tl f;
		sub = uu;
		if(uu == "180f"){
			b := array[1] of byte;
			fd := sys->open(dir+"/180f/2a19/value", Sys->OREAD);
			if(fd != nil && sys->read(fd, b, 1) == 1)
				sub = string int b[0]+"%";
		}else if(uu == "1800"){
			if((nm := trim(readfile(dir+"/1800/2a00/value"))) != nil)
				sub = nm;
		}
		l = ref Item(svcname(uu), sub, nil, None, 0) :: l;
	}
	l = ref Item("Disconnect", nil, "bdisc "+string i, None, 0) :: l;
	return rev(l);
}

btwrite(s: string): string
{
	fd := sys->open(BleMnt+"/ctl", Sys->OWRITE);
	if(fd == nil)
		return "Bluetooth is off";
	if(sys->fprint(fd, "%s", s) < 0)
		return sys->sprint("%r");
	return nil;
}

# blefs in a group of its own: it outlives Virgil's window
runblefs(c: Command, hci: string, done: chan of string)
{
	# only the standard descriptors: see runproc in sysupdate.b
	sys->pctl(Sys->NEWPGRP|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	{
		c->init(nil, "blefs" :: "-d" :: hci :: "-m" :: BleMnt :: nil);
		done <-= nil;
	}exception e{
	"fail:*" =>
		done <-= "Bluetooth did not start ("+e[5:]+")";
	}
}

btstart(): string
{
	if(bton())
		return nil;
	hci := bthci();
	if(hci == nil)
		return "This image has no Bluetooth";
	header("Turning Bluetooth on...");
	c := load Command "/dis/blefs.dis";
	if(c == nil)
		return sys->sprint("cannot load blefs: %r");
	done := chan of string;
	spawn runblefs(c, hci, done);
	if((e := <-done) != nil)
		return e;
	# the controller answers the reset within a second
	for(i := 0; i < 20; i++){
		if(btfield("addr") != nil)
			return nil;
		if((e = btfield("error")) != nil)
			break;
		sys->sleep(250);
	}
	sys->unmount(nil, BleMnt);
	if(e == nil)
		e = "no answer";
	return "The controller did not start: "+e;
}

btstop(): string
{
	header("Turning Bluetooth off...");
	bdevs = nil;
	if(sys->unmount(nil, BleMnt) < 0)
		return sys->sprint("cannot stop Bluetooth: %r");
	return nil;
}

btscan(): string
{
	header("Scanning...");
	if((e := btwrite("scan on")) != nil)
		return e;
	sys->sleep(4000);
	btwrite("scan off");
	(nil, ll) := sys->tokenize(readfile(BleMnt+"/devices"), "\n");
	l: list of ref Bdev;
	for(; ll != nil; ll = tl ll){
		(n, f) := sys->tokenize(hd ll, " ");
		if(n < 4)
			continue;
		d := ref Bdev(hd f, hd tl f, int hd tl tl f, joinw(tl tl tl f));
		if(d.name == "-")
			d.name = nil;
		# the named first, each kind by signal
		l = d :: l;
	}
	bdevs = array[len l] of ref Bdev;
	for(i := 0; l != nil; l = tl l)
		bdevs[i++] = hd l;
	for(i = 1; i < len bdevs; i++){
		d := bdevs[i];
		for(j := i; j > 0 && before(d, bdevs[j-1]); j--)
			bdevs[j] = bdevs[j-1];
		bdevs[j] = d;
	}
	first = 0;
	return nil;
}

before(a, b: ref Bdev): int
{
	if((a.name != nil) != (b.name != nil))
		return a.name != nil;
	return a.rssi > b.rssi;
}

btconnect(d: ref Bdev): string
{
	header("Connecting to "+d.label()+"...");
	if((e := btwrite("connect "+d.addr+" "+d.atype)) != nil)
		return e;
	# the link, then the services
	for(i := 0; i < 60; i++){
		st := btlink(d.addr);
		if(st == "ready")
			return nil;
		if(st == nil && i >= 2 && btfield("connecting") == nil)
			break;
		sys->sleep(250);
	}
	if(btlink(d.addr) != nil)
		return nil;		# the page shows the services as they come
	return "No answer from "+d.label();
}

#
# Wi-Fi
#

signal(rssi: int): string
{
	if(rssi >= -55)
		return "Excellent";
	if(rssi >= -67)
		return "Good";
	if(rssi >= -75)
		return "Fair";
	return "Weak";
}

wifivalue(): string
{
	(up, essid, nil) := wifi->status();
	if(up)
		return essid;
	return "Not connected";
}

wifiitems(): array of ref Item
{
	if(wifi == nil || !wifi->present())
		return array[] of {ref Item("No Wi-Fi radio", "This image was built without WiFi", nil, None, 0)};
	l: list of ref Item;
	(up, essid, rssi) := wifi->status();
	if(up){
		sub := "Connected  ·  "+signal(rssi)+sys->sprint(" (%d dBm)", rssi);
		a := wifi->address();
		if(a != nil)
			sub += "  ·  "+a;
		else
			sub += "  ·  no address yet";
		l = ref Item(essid, sub, nil, None, 0) :: l;
	}else
		l = ref Item("Not connected", "Pick a network in range", nil, None, 0) :: l;
	l = ref Item("Networks in range", "Scan, then tap one to join", "go wscan", More, 0) :: l;
	n := len wifi->known();
	ks := "None saved yet";
	if(n == 1)
		ks = "1 saved, joined by itself when in range";
	else if(n > 1)
		ks = string n+" saved, joined by themselves when in range";
	l = ref Item("Known networks", ks, "go wknown", More, 0) :: l;
	if(up)
		l = ref Item("Disconnect", "Stays off until you join again", "wleave", None, 0) :: l;
	return rev(l);
}

scanitems(): array of ref Item
{
	(up, cur, nil) := wifi->status();
	l: list of ref Item;
	for(i := 0; i < len aps; i++){
		a := aps[i];
		sub := signal(a.rssi)+"  ·  "+wifi->authname(a.auth);
		if(wifi->lookup(a.essid) != nil)
			sub += "  ·  saved";
		m := None;
		if(up && a.essid == cur)
			m = Chosen;
		l = ref Item(a.essid, sub, "wap "+string i, m, 0) :: l;
	}
	if(aps == nil)
		l = ref Item("Nothing in range", "Move closer, or scan again", nil, None, 0) :: l;
	l = ref Item("Scan again", "Takes a few seconds", "wrescan", None, 0) :: l;
	return rev(l);
}

knownitems(): array of ref Item
{
	nl := wifi->known();
	nets = array[len nl] of ref Net;
	for(i := 0; nl != nil; nl = tl nl)
		nets[i++] = hd nl;
	(up, cur, nil) := wifi->status();
	l: list of ref Item;
	for(i = 0; i < len nets; i++){
		sub := "Password saved";
		if(nets[i].psk == "")
			sub = "Open network";
		if(up && nets[i].essid == cur)
			sub = "Connected now  ·  "+sub;
		l = ref Item(nets[i].essid, sub, "go wnet "+string i, More, 0) :: l;
	}
	if(nets == nil)
		l = ref Item("No saved networks", "Join one from Networks in range", nil, None, 0) :: l;
	return rev(l);
}

doscan(): string
{
	header("Scanning...");
	(al, e) := wifi->scan();
	aps = array[len al] of ref Ap;
	for(i := 0; al != nil; al = tl al)
		aps[i++] = hd al;
	return e;
}

dojoin(n: ref Net): string
{
	header("Joining "+n.essid+"...");
	e := wifi->join(n);
	if(e == nil){
		page = "wifi";
		first = 0;
	}
	return e;
}

# the password page: an entry over the keyboard, Show and Join
passbody()
{
	rh := 40*u;
	tkcmd("frame .p.r0 -height "+string rh+" -bg "+paper);
	tkcmd("pack propagate .p.r0 0");
	tkcmd("label .p.r0.l -font "+SMALL+" -anchor w -bg "+paper+" -fg "+ink+
		" -text "+tk->quote(passfor.essid+"  ·  "+wifi->authname(passfor.auth)));
	show := "*";
	if(showpass)
		show = "";
	tkcmd("entry .p.r0.e -font "+TITLE+" -bg "+paper+" -fg "+ink+" -borderwidth 1 -relief sunken -show '"+show);
	tkcmd("pack .p.r0.l -side top -fill x -padx "+string (10*u));
	tkcmd("pack .p.r0.e -side top -fill x -padx "+string (10*u));
	tkcmd("bind .p.r0.e <Key-\n> {send cmd wconnect}");
	tkcmd("pack .p.r0 -side top -fill x");
	hline(".p.r0s");
	tkcmd("pack .p.r0s -side top -fill x");
	tkcmd("frame .p.r1 -height "+string rh+" -bg "+paper);
	tkcmd("pack propagate .p.r1 0");
	sv := "Show";
	if(showpass)
		sv = "Hide";
	item(".p.r1.c0", ref Item(sv, "the password", "wshow", None, 0), W/2);
	vline(".p.r1.s");
	item(".p.r1.c1", ref Item("Join", "Enter does it too", "wconnect", None, 1), W - W/2 - 1);
	tkcmd("pack .p.r1.c0 .p.r1.s -side left -fill y");
	tkcmd("pack .p.r1.c1 -side left -fill both -expand 1");
	tkcmd("pack .p.r1 -side top -fill x");
	tkcmd("focus .p.r0.e");
	tkclient->wmctl(t, "kbdfocus 1");
}

# a page with an entry over the keyboard: the Wi-Fi password, or one
# of a service's settings
typing(): int
{
	return page == "wpass" || len page > 7 && page[0:7] == "sfield ";
}

keyboard(on: int)
{
	fd := sys->open("/chan/keyboard", Sys->OWRITE);
	if(!on){
		if(fd != nil)
			sys->fprint(fd, "hide");
		return;
	}
	if(fd != nil)
		return;		# already up
	k := load Kbd "/dis/wm/keyboard.dis";
	if(k == nil)
		return;
	# not through a function of ours: see keyboard in wm/todo.b
	spawn k->init(drawctxt, "keyboard" :: nil);
}

showntheme(): string
{
	if(pendtheme != "")
		return pendtheme;
	return theme->current().name;
}

shownscale(): int
{
	if(pendscale != 0)
		return pendscale;
	return ss->scale();
}

themeitems(): array of ref Item
{
	shown := showntheme();
	l: list of ref Item;
	for(i := 0; i < len themes; i++){
		c := theme->get(themes[i]);
		l = ref Item(c.label, c.desc, "theme "+c.name, mark(themes[i] == shown), 0) :: l;
	}
	return withrestart(l);
}

scaleitems(): array of ref Item
{
	if(!ss->canscale())
		return array[] of {ref Item("Fixed", "This screen has one scale", nil, None, 0)};
	sc := shownscale();
	l := ref Item("Small  (1×)", "800×480: more room, small targets", "scale 1", mark(sc == 1), 0) ::
		ref Item("Large  (2×)", "400×240: big text, finger-sized", "scale 2", mark(sc == 2), 0) :: nil;
	return withrestart(l);
}

poweritems(): array of ref Item
{
	pw := ss->power();
	cur := "";
	if(pw != nil)
		cur = pw.profile;
	a := array[len profiles] of ref Item;
	for(i := 0; i < len profiles; i++){
		c := "power "+profiles[i];
		if(pw == nil)
			c = nil;
		a[i] = ref Item(plabels[i], ss->profiledesc(profiles[i]), c, mark(profiles[i] == cur), 0);
	}
	return a;
}

regionitems(): array of ref Item
{
	cur := curzone();
	l: list of ref Item;
	for(rl := regions; rl != nil; rl = tl rl){
		rg := hd rl;
		if(rg == "UTC"){
			l = ref Item("UTC", "Coordinated Universal Time", "tz UTC", mark(cur == "UTC"), 0) :: l;
			continue;
		}
		n := 0;
		sub := "";
		for(i := 0; i < len zones; i++)
			if(zones[i].region == rg){
				n++;
				if(zones[i].file == cur)
					sub = zones[i].label;
			}
		if(sub == "")
			sub = string n+" places";
		l = ref Item(rg, sub, "go zr "+rg, More, 0) :: l;
	}
	return rev(l);
}

zoneitems(region: string): array of ref Item
{
	cur := curzone();
	now := 0;
	if(daytime != nil)
		now = daytime->now();
	l: list of ref Item;
	for(i := 0; i < len zones; i++){
		if(zones[i].region != region)
			continue;
		off := zoneoff(zones[i].file, now);
		sub := utcoff(off);
		if(now >= ClockMin){
			s := (now + off) % 86400;
			if(s < 0)
				s += 86400;
			sub += sys->sprint("  ·  now %.2d:%.2d", s/3600, s/60%60);
		}
		l = ref Item(zones[i].label, sub, "tz "+zones[i].file, mark(zones[i].file == cur), 0) :: l;
	}
	return rev(l);
}

#
# Clock: the time from the network.  The timesync service does the
# work (appl/sticky/cmd/timesync.b); here are its /chan/timesync and
# the ntpsync= it reads at boot.
#

Timesync: con "/chan/timesync";
everyvals := array[] of {"1h", "6h", "12h", "1d", "boot", "off"};
everylabels := array[] of {"Every hour", "Every 6 hours", "Every 12 hours", "Once a day", "Only at start", "Off"};
everydescs := array[] of {"", "", "", "", "Once, when the Sticky starts", "Only with Sync now"};

# the service's state as (name, value) pairs; nil when it is not running
clockstate(): list of (string, string)
{
	s := readfile(Timesync);
	if(s == nil)
		return nil;
	l: list of (string, string);
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines)
		l = split(hd lines) :: l;
	return l;
}

clockget(st: list of (string, string), name: string): string
{
	for(; st != nil; st = tl st)
		if((hd st).t0 == name)
			return (hd st).t1;
	return nil;
}

# how often: the service's, or what it will read at the next boot
clockevery(st: list of (string, string)): string
{
	if((v := clockget(st, "every")) != nil)
		return v;
	if((v = ss->get("ntpsync")) != nil)
		return v;
	return "6h";
}

# "16:20", or "18 Dec" when it was not in the last day
clockwhen(t: int): string
{
	if(daytime == nil)
		return "done";
	tm := daytime->local(t);
	now := daytime->now();
	if(now - t < 86400 && now - t > -86400)
		return sys->sprint("%.2d:%.2d", tm.hour, tm.min);
	months := array[] of {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	return sys->sprint("%d %s", tm.mday, months[tm.mon % 12]);
}

clockvalue(): string
{
	st := clockstate();
	if(st == nil)
		return "No network clock";
	at := int clockget(st, "synced");
	if(at != 0)
		return "Synced "+clockwhen(at);
	if(clockevery(st) == "off")
		return "Sync off";
	return "Not synced yet";
}

clockitems(): array of ref Item
{
	st := clockstate();
	l: list of ref Item;
	if(st == nil)
		l = ref Item("No network clock", "The time service starts with the network", nil, None, 0) :: l;
	else{
		sub := "Never synced";
		at := int clockget(st, "synced");
		if(at != 0)
			sub = "Last: "+clockwhen(at)+" from "+clockget(st, "server");
		if((e := clockget(st, "error")) != nil)
			sub = "Failed: "+e;
		l = ref Item("Sync now", sub, "csync", None, 0) :: l;
	}
	cur := clockevery(st);
	found := 0;
	for(i := 0; i < len everyvals; i++){
		found |= everyvals[i] == cur;
		l = ref Item(everylabels[i], everydescs[i], "cevery "+everyvals[i], mark(everyvals[i] == cur), 0) :: l;
	}
	if(!found)	# set by hand in /data/config
		l = ref Item("Every "+cur, "From /data/config", "cevery "+cur, Chosen, 0) :: l;
	return rev(l);
}

# save how often, and tell the service
setclockevery(v: string): string
{
	if((e := ss->set("ntpsync", v)) != nil)
		return e;
	fd := sys->open(Timesync, Sys->OWRITE);
	if(fd != nil && sys->fprint(fd, "every %s", v) < 0)
		return sys->sprint("%r");
	return nil;
}

wallitems(): array of ref Item
{
	pics = wp->pictures();
	cur := wp->saved();
	l := ref Item("None", "Plain paper, the theme's own colour", "wall none", mark(cur == nil), 0) :: nil;
	for(i := 0; i < len pics; i++){
		p := pics[i];
		where := "Comes with the system";
		if(len p.path > 6 && p.path[0:6] == "/n/sd/")
			where = "On the microSD card";
		else if(len p.path > 6 && p.path[0:6] == "/data/")
			where = "In the device's memory";
		l = ref Item(p.label, where, "wall "+string i, mark(p.path == cur), 0) :: l;
	}
	l = ref Item("Add your own", "PNG or JPEG up to 1 megapixel in wallpapers/ on the microSD card or in /data", nil, None, 0) :: l;
	return rev(l);
}

aboutitems(): array of ref Item
{
	if(sens == nil)
		sens = readsens();
	if(!micrun){
		micrun = 1;
		spawn micproc();
	}
	l: list of ref Item;
	sb := sens.battery;
	if(sb == nil)
		l = ref Item("Battery", "No fuel gauge answers", nil, None, 0) :: l;
	else{
		v := ss->keyval(sb, "percent")+" "+ss->keyval(sb, "status");
		if((mv := ss->keyval(sb, "voltage")) != nil)
			v += ", "+mv;
		if((bt := ss->keyval(sb, "temp")) != nil)
			v += ", "+bt;
		l = ref Item("Battery", v, nil, None, 0) :: l;
		l = ref Item("Current", current(sb), nil, None, 0) :: l;
	}
	l = ref Item("Climate", climate(sens.th), nil, None, 0) :: l;
	(acc, rot) := motion(sens.imu);
	l = ref Item("Motion", acc, nil, None, 0) :: l;
	l = ref Item("Rotation", rot, nil, None, 0) :: l;
	mic := micdb;
	if(mic == nil)
		mic = "listening...";
	l = ref Item("Sound level", mic, nil, None, 0) :: l;
	if(sens.rtc != nil)
		l = ref Item("Clock chip", sens.rtc, nil, None, 0) :: l;
	pw := ss->power();
	if(pw != nil){
		l = ref Item("Processor", sys->sprint("%d MHz, %s profile", pw.cpu, pw.profile), nil, None, 0) :: l;
		l = ref Item("Up", ss->uptime(pw.uptime), nil, None, 0) :: l;
	}
	if(sens.mem != nil)
		l = ref Item("Memory", sens.mem, nil, None, 0) :: l;
	if((kv := kernelversion()) != nil)
		l = ref Item("System", kv, nil, None, 0) :: l;
	l = ref Item("Network", netinfo(), nil, None, 0) :: l;
	if(wifi != nil && wifi->present())
		l = ref Item("Wi-Fi", wifivalue(), nil, None, 0) :: l;
	l = ref Item("Screen", sys->sprint("%d×%d, %d× scale", W, H+Bar, ss->scale()), nil, None, 0) :: l;
	l = ref Item("Time zone", zonelabel(curzone()), nil, None, 0) :: l;
	return rev(l);
}

readsens(): ref Sens
{
	m := readfile("/dev/memstat");
	if(m != nil){
		# "sram 9/32K kernel 384K\npsram 453/7792K fb 400K\n"
		(nil, ll) := sys->tokenize(m, "\n");
		m = nil;
		for(; ll != nil; ll = tl ll){
			(nf, f) := sys->tokenize(hd ll, " ");
			if(nf >= 2){
				if(m != nil)
					m += ", ";
				m += (hd f)+" "+hd tl f;
			}
		}
	}
	return ref Sens(trim(readfile("/dev/battery")), trim(readfile("/dev/th")),
		trim(readfile("/dev/imu")), trim(readfile("/dev/rtc")), m);
}

# "current=-120mA": the battery's current, as what it means
current(b: string): string
{
	c := ss->keyval(b, "current");
	if(c == nil)
		return "unknown";
	ma := int c;
	v := "";
	if(ma < 0)
		v = sys->sprint("Drawing %d mA", -ma);
	else if(ma > 0)
		v = sys->sprint("Charging at %d mA", ma);
	else
		v = "No current";
	if((cap := ss->keyval(b, "capacity")) != nil)
		v += ", "+cap+" left";
	return v;
}

climate(th: string): string
{
	(n, f) := sys->tokenize(th, " ");
	if(n < 2)
		return "No sensor answers";
	return (hd f)+" °C, "+(hd tl f)+" % humidity";
}

# /dev/imu: "ax ay az gx gy gz"
motion(s: string): (string, string)
{
	(n, f) := sys->tokenize(s, " ");
	if(n < 6)
		return ("No sensor answers", "No sensor answers");
	a := array[6] of string;
	for(i := 0; i < 6; i++){
		a[i] = hd f;
		f = tl f;
	}
	return (sys->sprint("x %s  y %s  z %s g", a[0], a[1], a[2]),
		sys->sprint("x %s  y %s  z %s °/s", a[3], a[4], a[5]));
}

# the "kernel:" line of /dev/ota
kernelversion(): string
{
	(nil, ll) := sys->tokenize(readfile("/dev/ota"), "\n");
	for(; ll != nil; ll = tl ll){
		l := hd ll;
		if(len l > 7 && l[0:7] == "kernel:"){
			l = trim(l[7:]);
			while(l != nil && (l[0] == ' ' || l[0] == '\t'))
				l = l[1:];
			return l;
		}
	}
	return nil;
}

# The microphone's level while the Board page is open: 0.1 s of sound a
# second (after 0.1 s for the microphone to settle), as dB below full
# scale.  A process of its own: a read of /dev/mic blocks.
micproc()
{
	if(math == nil)
		math = load Math Math->PATH;
	buf := array[3200] of byte;
	while(page == "about" && onscreen){
		fd := sys->open("/dev/mic", Sys->OREAD);
		if(fd == nil || math == nil){
			micdb = "No microphone";
			break;
		}
		got := 0;
		for(pass := 0; pass < 2; pass++){
			got = 0;
			while(got < len buf){
				n := sys->read(fd, buf[got:], len buf - got);
				if(n <= 0)
					break;
				got += n;
			}
		}
		fd = nil;
		if(got < 2){
			micdb = "No sound comes in";
			break;
		}
		sum := 0.0;
		ns := got/2;
		for(i := 0; i < ns; i++){
			v := int buf[2*i] | (int buf[2*i+1] << 8);
			if(v >= 32768)
				v -= 65536;
			sum += real v * real v;
		}
		rms := math->sqrt(sum / real ns);
		db := -96;
		if(rms >= 1.0)
			db = int (20.0 * math->log10(rms / 32768.0) - 0.5);
		micdb = sys->sprint("%d dB below full scale", -db);
		sys->sleep(900);
	}
	micrun = 0;
}

withrestart(l: list of ref Item): array of ref Item
{
	if(pending() != "")
		l = ref Item("Restart now", pending(), "restart", None, 1) :: l;
	return rev(l);
}

# what waits for a restart, or ""
pending(): string
{
	what := "";
	if(pendtheme != "")
		what = theme->get(pendtheme).label+" theme";
	if(pendscale != 0){
		if(what != "")
			what += " and ";
		what += sys->sprint("%d× scale", pendscale);
	}
	return what;
}

onoff(v: int): string
{
	case v {
	0 =>	return "Off";
	1 =>	return "On";
	}
	return "Not on this board";
}

firstword(s: string): string
{
	(nil, l) := sys->tokenize(s, " ");
	if(l == nil)
		return s;
	return hd l;
}

netinfo(): string
{
	fd := sys->open("/net/ipifc/0/status", Sys->OREAD);
	if(fd == nil)
		return "not connected";
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return "not connected";
	# "device ... \n\taddr mask net ...": the first address
	(nil, lines) := sys->tokenize(string buf[0:n], "\n");
	for(; lines != nil; lines = tl lines){
		(nf, f) := sys->tokenize(hd lines, " \t");
		if(nf >= 2 && hd f != "device" && hd f != "0.0.0.0" && hd f != "::")
			return hd f;
	}
	return "no address yet";
}

#
# Time zones
#

readzones()
{
	(nil, lines) := sys->tokenize(readfile(ZoneList), "\n");
	l: list of Zone;
	n := 0;
	for(; lines != nil; lines = tl lines){
		(nf, f) := sys->tokenize(hd lines, "|");
		if(nf != 3)
			continue;
		z := Zone(hd f, hd tl f, hd tl tl f);
		l = z :: l;
		n++;
		if(!member(z.region, regions))
			regions = z.region :: regions;
	}
	regions = revs(regions);
	zones = array[n] of Zone;
	for(; l != nil; l = tl l)
		zones[--n] = hd l;
}

# the file name of the zone in use ("America_Sao_Paulo"), "UTC" if none
curzone(): string
{
	s := ss->zone();
	for(i := len s - 1; i >= 0; i--)
		if(s[i] == '/')
			return s[i+1:];
	return s;
}

# the label up to its first comma: "São Paulo"
zonelabel(file: string): string
{
	for(i := 0; i < len zones; i++)
		if(zones[i].file == file){
			l := zones[i].label;
			for(j := 0; j < len l; j++)
				if(l[j] == ',' || l[j] == '(')
					return trim(l[0:j]);
			return l;
		}
	return file;
}

# the zone's offset east of UTC at time now (seconds), as Daytime does it
zoneoff(file: string, now: int): int
{
	(n, f) := sys->tokenize(readfile("/locale/"+file), " \t\n");
	if(n < 4)
		return 0;
	std := int hd tl f;
	dl := int hd tl tl tl f;
	f = tl tl tl tl f;
	t := now + std;
	for(; f != nil && tl f != nil; f = tl tl f)
		if(t >= int hd f && t < int hd tl f)
			return dl;
	return std;
}

utcoff(off: int): string
{
	if(off == 0)
		return "UTC";
	sign := "+";
	if(off < 0){
		sign = "-";
		off = -off;
	}
	if(off % 3600 == 0)
		return sys->sprint("UTC%s%d", sign, off/3600);
	return sys->sprint("UTC%s%d:%.2d", sign, off/3600, off/60%60);
}

setzone(file: string): string
{
	return ss->setzone("/locale/"+file);
}

#
# Taps
#

docmd(c: string)
{
	(what, arg) := split(c);
	case what {
	"press" =>
		# the touch panel reports every move of a held finger as
		# another press: keep where it went down
		if(pressing)
			return;
		(nil, f) := sys->tokenize(arg, " ");
		if(len f >= 2){
			pressx = int hd f;
			pressy = int hd tl f;
			pressing = 1;
		}
		return;
	"release" =>
		pressing = 0;
		(n, f) := sys->tokenize(arg, " ");
		if(n < 3)
			return;
		dx := int hd f - pressx;
		dy := int hd tl f - pressy;
		if(dy*dy > (12*u)*(12*u) && dy*dy > 2*dx*dx){
			# the rows follow the finger, drawn once, when it lifts
			n := (rowpx()/2 - dy) / rowpx();
			if(dy > 0)
				n = -((rowpx()/2 + dy) / rowpx());
			if(n == 0)
				n = 1 - 2*(dy > 0);
			c = "sbar scroll "+string n+" unit";
		}else
			c = joinw(tl tl f);
		if(c == "none")
			return;
		(what, arg) = split(c);
	}
	case what {
	"pgbox" =>
		# a tap on the message box: y, where its button begins, command
		(n, f) := sys->tokenize(arg, " ");
		if(n < 3 || int hd f < int hd tl f)
			return;
		c = joinw(tl tl f);
		(what, arg) = split(c);
	"sbar" =>
		n := pageui->scroll(arg, first, shown, total, step);
		if(n == first)
			return;
		first = n;
		pageui->setbar(t, ".sb", first, shown, total);
		tkcmd("update");
		moves++;
		if(!settling){
			settling = 1;
			spawn settler();
		}
		return;
	* =>
		if(msg != "" && what != "close"){
			# the box is up: a tap beside it only closes it
			what = "ok";
		}
	}
	if(what == "ok"){
		# without a redraw: what is typed under it stays
		msg = "";
		endbox();
		return;
	}
	if(busy != ""){
		# Back gives up a check or a catalog read; what writes to the
		# flash (an update, an app) runs to its end, which the timeouts
		# of lib/https bound
		if(what == "back" && (busy == "check" || busy == "catalog"))
			cancelwork();
		else if(what != "close" && what != "up" && what != "down")
			return;		# the header says what is going on
	}
	msg = "";
	e: string;
	case what {
	"go" =>
		page = arg;
		if(page == "wscan")
			e = doscan();
		if(page == "bscan" && len bdevs == 0)
			e = btscan();
		if(page == "update" && rel == nil && relerr == ""){
			o := upd->ota();
			if(o.ok && !o.trial && !o.staged){
				first = 0;
				render();
				startwork("check", "Checking GitHub...");
				return;
			}
		}
		if(page == "appcat" && len cat == 0){
			first = 0;
			startwork("catalog", "Loading the catalog...");
			return;
		}
		if(len page > 7 && page[0:7] == "sfield "){
			showpass = 0;
			keyboard(1);
		}
		first = startat(page);
	"back" =>
		if(typing())
			keyboard(0);
		(nil, parent, nil, nil) := pageitems(page);
		if(parent == nil)
			parent = "home";
		page = parent;
		first = 0;
	"up" =>
		first -= perpage();
		if(first < 0)
			first = 0;
	"down" =>
		first += perpage();
	"close" =>
		keyboard(0);
		sys->fprint(sys->open("/prog/"+string sys->pctl(0, nil)+"/ctl", Sys->OWRITE), "killgrp");
		exit;
	"theme" =>
		if(arg == theme->current().name)
			pendtheme = "";
		else
			pendtheme = arg;
	"power" =>
		e = ss->setpower(arg, 1);
	"scale" =>
		n := int arg;
		if(n == ss->scale())
			pendscale = 0;
		else
			pendscale = n;
	"sound" =>
		e = ss->setsound(arg == "on", 1);
		if(e == nil && arg == "on")
			ss->beep(2000, 15);
	"charge" =>
		e = ss->setcharge(arg == "on", 1);
	"tz" =>
		e = setzone(arg);
	"csync" =>
		startwork("csync", "Asking the time...");
		return;
	"cevery" =>
		e = setclockevery(arg);
	"wall" =>
		path := "";
		if(arg != "none"){
			i := int arg;
			if(i < 0 || i >= len pics)
				break;
			path = pics[i].path;
		}
		if(wp == nil)
			break;
		e = wp->save(path);
		if(e == nil){
			tkclient->wmctl(t, sys->sprint("wallpaper %q", path));
			if(path != nil)
				e = "Close Virgil to see it";
		}
	"sleepscr" =>
		v := "";
		if(arg == "dark")
			v = "dark";
		e = ss->set("sleepscreen", v);
	"wleave" =>
		e = wifi->leave();
	"bton" =>
		e = btstart();
	"btoff" =>
		e = btstop();
	"brescan" =>
		e = btscan();
	"bconn" =>
		i := int arg;
		if(i >= 0 && i < len bdevs)
			e = btconnect(bdevs[i]);
	"bdisc" =>
		i := int arg;
		if(i >= 0 && i < len bdevs)
			e = btwrite("disconnect "+bdevs[i].addr);
	"wrescan" =>
		e = doscan();
	"wap" =>
		i := int arg;
		if(i < 0 || i >= len aps)
			break;
		a := aps[i];
		if((n := wifi->lookup(a.essid)) != nil)
			e = dojoin(n);
		else if(a.auth == 0)
			e = dojoin(ref Net(a.essid, "", 0));
		else{
			passfor = a;
			showpass = 0;
			page = "wpass";
			keyboard(1);
		}
	"wshow" =>
		pw := tkcmd(".p.r0.e get");
		showpass = !showpass;
		render();
		tkcmd(".p.r0.e insert 0 "+tk->quote(pw));
		tkcmd("update");
		return;
	"wconnect" =>
		if(passfor == nil)
			break;
		pw := tkcmd(".p.r0.e get");
		if(pw != nil && pw[0] == '!')
			pw = "";
		keyboard(0);
		e = dojoin(ref Net(passfor.essid, pw, passfor.auth == 6));
		pw = nil;
		if(e != nil){
			msg = e;
			page = "wpass";
			keyboard(1);
		}
	"areload" =>
		startwork("catalog", "Loading the catalog...");
		return;
	"ucheck" =>
		startwork("check", "Checking GitHub...");
		return;
	"uinstall" =>
		if(rel == nil)
			break;
		startwork("install", "Starting...");
		return;
	"uconfirm" =>
		e = upd->confirm();
	"urollback" =>
		header("Going back...");
		e = upd->rollback();
		if(e == nil)
			e = upd->reboot();
	"ucancel" =>
		e = upd->cancel();
	"ureboot" =>
		header("Restarting...");
		e = upd->reboot();
	"ainstall" =>
		i := int arg;
		if(i < 0 || i >= len cat)
			break;
		startwork("app "+string i, "Getting "+cat[i].title+"...");
		return;
	"sdrestart" =>
		header("Restarting...");
		e = reboot();
	"sdformat" =>
		if(sd == nil)
			break;
		startwork("sdformat", "Formatting the card...");
		return;
	"aopen" =>
		e = upd->run(drawctxt, upd->lookup(arg));
	"sstart" =>
		if(svc == nil || (sv := svc->lookup(arg)) == nil)
			break;
		header("Starting "+sv.title+"...");
		e = svc->start(sv);
	"sstop" =>
		if(svc != nil)
			e = svc->stop(arg);
	"sboot" =>
		if(svc == nil || (sv := svc->lookup(arg)) == nil)
			break;
		e = svc->setauto(sv, !svc->auto(sv));
	"sshow" =>
		v := tkcmd(".p.r0.e get");
		showpass = !showpass;
		render();
		tkcmd(".p.r0.e delete 0 end");
		tkcmd(".p.r0.e insert 0 "+tk->quote(v));
		tkcmd("update");
		return;
	"ssave" =>
		(nil, rest) := split(page);
		(sn, fname) := split(rest);
		v := tkcmd(".p.r0.e get");
		if(v != nil && v[0] == '!')
			v = "";
		# a value the field's pattern refuses: say so and stay
		if(svc != nil && (ce := svc->check(fieldof(sn, fname), v)) != nil){
			msg = ce;
			render();
			tkcmd(".p.r0.e insert 0 "+tk->quote(v));
			tkcmd("update");
			return;
		}
		keyboard(0);
		if(svc != nil)
			e = svc->set(sn, fname, v);
		v = nil;
		# a running service takes the new value now: start it again
		if(e == nil && svc != nil && svc->running(sn) && (sv := svc->lookup(sn)) != nil){
			header("Starting "+sv.title+" again...");
			e = svc->stop(sn);
			sys->sleep(500);
			if(e == nil)
				e = svc->start(sv);
		}
		page = "svc "+sn;
		first = 0;
	"aremove" =>
		if(svc != nil && svc->lookup(arg) != nil)
			svc->stop(arg);
		e = upd->removeapp(arg);
		if(e == nil){
			page = "apps";
			first = 0;
		}
	"wjoin" =>
		i := int arg;
		if(i >= 0 && i < len nets)
			e = dojoin(nets[i]);
	"wforget" =>
		i := int arg;
		if(i >= 0 && i < len nets)
			e = wifi->forget(nets[i].essid);
		page = "wknown";
		first = 0;
	"restart" =>
		if(pending() == "")
			return;
		header("Restarting...");
		if(pendtheme != ""){
			e = theme->save(pendtheme);
			if(e == nil)
				pendtheme = "";
		}
		if(e == nil && pendscale != 0){
			e = ss->setscale(pendscale);	# returns only on error
			pendscale = 0;
		}
		if(e == nil)
			e = reboot();
	}
	if(e != nil)
		msg = e;
	sys->print("virgil: %s -> %s\n", c, page);
	render();
}

# a page opens on the part that holds the choice in use
startat(p: string): int
{
	(nil, nil, items, grid) := pageitems(p);
	n := nrows();
	if(grid)
		n *= 2;
	for(i := 0; i < len items; i++)
		if(items[i].mark == Chosen)
			return i / n * n;
	return 0;
}

reboot(): string
{
	fd := sys->open("/dev/epdctl", Sys->OWRITE);
	if(fd == nil || sys->fprint(fd, "reboot") < 0)
		return sys->sprint("cannot restart: %r");
	return nil;
}

#
# Drawing.  Every page is rebuilt from scratch: a header (Back or Close,
# the page turners, the name) and rows that share the height left.
#

# what is above and under the rows: the window's border, its title bar
# (the app's name, nothing else), the page line and its rule
hh(): int
{
	n := 2 + titlebar->height(t);
	if(hasline())
		n += lineh() + 1;
	return n;
}

# the first page has no Back, so it needs no line
hasline(): int
{
	return page != "home";
}

lineh(): int
{
	return 24*u;
}

nrows(): int
{
	n := (H - hh()) / (38*u);
	if(n < 1)
		n = 1;
	return n;
}

# The scroll bar sends a move for every step of the pointer, the arrows
# and the wheel one for every click.  The slider follows them; the rows
# are drawn when they pause, or twice a second while they do not.
settler()
{
	for(i := 0; i < 4; i++){
		n := moves;
		sys->sleep(120);
		if(n == moves)
			break;
	}
	settlec <-= 1;
}

# the panel's pixels a row takes, its rule included
rowpx(): int
{
	return (H - hh()) / nrows();
}

perpage(): int
{
	(nil, nil, nil, grid) := pageitems(page);
	if(grid)
		return 2*nrows();
	return nrows();
}

render()
{
	draw1();
	endbox();
}

draw1()
{
	laststate = statekey();
	(title, parent, items, grid) := pageitems(page);
	rows := nrows();
	per := rows;
	if(grid)
		per *= 2;
	total = len items;
	step = grid+1;
	shown = per;
	first = pageui->clamp(first, shown, total, step);

	# The same page with only some second lines changed (the Board's
	# sensors, once a second): change those labels in place.  Building
	# the ~100 widgets of a page again every second cost CPU, a whole
	# page of e-ink, and memory that did not come back (~14 KB/s on the
	# Board, until the wm itself had none left).
	if(!typing()){
		n := len items - first;
		if(n > per)
			n = per;
		shape := sys->sprint("%s %d %d %d %d %q %d", page, first, rows, grid, total, title, n);
		subs := array[n] of string;
		for(i := 0; i < n; i++){
			it := items[first+i];
			shape += sys->sprint(" %q %q %d %d %d", it.title, it.cmd, it.mark, it.inv, it.sub == nil);
			subs[i] = it.sub;
		}
		if(drawn && shape == lastshape && len lastsubs == n){
			changed := 0;
			for(i = 0; i < n; i++){
				if(subs[i] == lastsubs[i])
					continue;
				w := sys->sprint(".p.r%d.c%d.x.s", i/(grid+1), i%(grid+1));
				tkcmd(w+" configure -text "+tk->quote(subs[i]));
				changed = 1;
			}
			lastsubs = subs;
			if(changed)
				tkcmd("update");
			return;
		}
		lastshape = shape;
		lastsubs = subs;
	}else
		lastshape = "";
	if(drawn)
		tkcmd("destroy .p");
	drawn = 1;
	bar := total > per && !typing();
	# the page line and the scroll bar stay while the rows move
	head := sys->sprint("%q %q %d", page, title, bar);
	if(head != lasthead){
		lasthead = head;
		for(l := ".h" :: ".hs" :: ".sb" :: ".sbs" :: nil; l != nil; l = tl l)
			tk->cmd(t, "destroy "+hd l);	# or there was none
		if(hasline()){
			tkcmd("frame .h -height "+string lineh()+" -bg "+paper);
			tkcmd("pack propagate .h 0");
			if(parent != nil){
				# the chevron and the word are one target
				tkcmd("frame .h.back -bg "+paper);
				tkcmd("label .h.back.i -image gback -bg "+paper);
				tkcmd("label .h.back.t -text Back -font "+TITLE+" -bg "+paper+" -fg "+ink);
				tkcmd("pack .h.back.i -side left -fill y -padx "+string (4*u));
				tkcmd("pack .h.back.t -side left -fill y -padx "+string (6*u));
				for(bl := ".h.back" :: ".h.back.i" :: ".h.back.t" :: nil; bl != nil; bl = tl bl)
					tkcmd("bind "+hd bl+" <ButtonRelease-1> {send cmd back}");
				vline(".h.s0");
				tkcmd("pack .h.back .h.s0 -side left -fill y");
			}
			tkcmd("label .h.t -font "+TITLE+" -anchor w -bg "+paper+" -fg "+ink+" -text "+tk->quote(title));
			tkcmd("pack .h.t -side left -fill both -expand 1 -padx "+string (8*u));
			tkcmd("pack .h -side top -fill x");
			hline(".hs");
			tkcmd("pack .hs -side top -fill x");
		}
		if(bar){
			tkcmd("scrollbar .sb -command {send cmd sbar}");
			if(u == 2)
				tkcmd(".sb configure -width 20");	# for a finger, at scale 1
			wheel(".sb");
			vline(".sbs");
			tkcmd("pack .sb .sbs -side left -fill y");
		}
	}
	if(bar)
		pageui->setbar(t, ".sb", first, per, total);
	tkcmd("frame .p -bg "+paper);

	if(page == "wpass"){
		passbody();
		tkcmd("pack .p -fill both -expand 1");
		tkcmd("update");
		return;
	}
	if(typing()){
		fieldbody();
		tkcmd("pack .p -fill both -expand 1");
		tkcmd("update");
		return;
	}

	# rows
	cw := W - 2;
	if(bar)
		cw -= int tkcmd(".sb cget -actwidth") + 3;
	rh := (H - hh() - (rows-1)) / rows;
	k := first;
	for(r := 0; r < rows; r++){
		f := ".p.r"+string r;
		tkcmd("frame "+f+" -height "+string rh+" -bg "+paper);
		tkcmd("pack propagate "+f+" 0");
		if(grid){
			w := f+".c0";
			cell(w, items, k, cw/2);
			vline(f+".s");
			tkcmd("pack "+w+" -side left -fill y");
			tkcmd("pack "+f+".s -side left -fill y");
			w = f+".c1";
			cell(w, items, k+1, cw - cw/2 - 1);
			tkcmd("pack "+w+" -side left -fill both -expand 1");
			k += 2;
		}else{
			w := f+".c0";
			cell(w, items, k, cw);
			tkcmd("pack "+w+" -side left -fill both -expand 1");
			k++;
		}
		tkcmd("pack "+f+" -side top -fill x");
		if(r < rows-1 && k < len items){
			hline(f+"s");
			tkcmd("pack "+f+"s -side top -fill x");
		}
	}
	tkcmd("pack .p -fill both -expand 1");
	tkcmd("update");
}

cell(w: string, items: array of ref Item, k: int, width: int)
{
	if(k < len items)
		item(w, items[k], width);
	else{
		tkcmd("frame "+w+" -bg "+paper+" -width "+string width);
		touch(w, "none");
	}
}

# one tile or row: the title over the second line, the mark on the right
item(w: string, it: ref Item, width: int)
{
	bg := paper;
	fg := ink;
	if(it.inv){
		bg = ink;
		fg = paper;
	}
	tkcmd("frame "+w+" -bg "+bg+" -width "+string width);
	tkcmd("pack propagate "+w+" 0");
	pad := string (10*u);
	ws := w :: nil;
	if(it.mark != None){
		m := "goff";
		case it.mark {
		Chosen =>	m = "gon";
		More =>	m = "gmore";
		}
		tkcmd("label "+w+".m -image "+m+" -bg "+bg);
		tkcmd("pack "+w+".m -side right -fill y -padx "+pad);
		ws = (w+".m") :: ws;
	}
	tkcmd("frame "+w+".x -bg "+bg);
	tkcmd("label "+w+".x.t -font "+TITLE+" -anchor sw"+
		" -bg "+bg+" -fg "+fg+" -text "+tk->quote(it.title));
	ws = (w+".x") :: (w+".x.t") :: ws;
	if(it.sub != nil){
		tkcmd("label "+w+".x.s -font "+SMALL+" -anchor nw"+
			" -bg "+bg+" -fg "+fg+" -text "+tk->quote(it.sub));
		tkcmd("pack "+w+".x.t "+w+".x.s -side top -fill both -expand 1");
		ws = (w+".x.s") :: ws;
	}else{
		tkcmd(w+".x.t configure -anchor w");
		tkcmd("pack "+w+".x.t -side top -fill both -expand 1");
	}
	tkcmd("pack "+w+".x -side left -fill both -expand 1 -padx "+pad);
	c := it.cmd;
	if(c == nil)
		c = "none";
	for(; ws != nil; ws = tl ws)
		touch(hd ws, c);
}

# a tap runs the item's command; a vertical swipe across the rows turns
# the page instead (one e-ink update a swipe, no smear)
wheel(w: string)
{
	tkcmd("bind "+w+" <ButtonPress-4> {send cmd sbar scroll -1 unit}");
	tkcmd("bind "+w+" <ButtonPress-5> {send cmd sbar scroll 1 unit}");
}

touch(w, c: string)
{
	tkcmd("bind "+w+" <ButtonPress-1> {send cmd press %X %Y}");
	tkcmd("bind "+w+" <ButtonRelease-1> {send cmd release %X %Y "+c+"}");
	wheel(w);
}

button(w, img: string, width: int, c: string)
{
	tkcmd("label "+w+" -image "+img+" -width "+string width+" -bg "+paper);
	tkcmd("bind "+w+" <ButtonRelease-1> {send cmd "+c+"}");
}

#
# The marks and arrows, drawn here so they are crisp and finger-sized at
# both scales (the fonts' symbols are a few pixels tall): ink where the
# mask is set, as wm/toolbar does its icons.
#
glyphs(d: ref Display)
{
	s := 16*u;
	glyph(d, "goff", s, Choice);
	glyph(d, "gon", s, Chosen);
	glyph(d, "gmore", s, More);
	glyph(d, "gback", s, 'b');
}

glyph(d: ref Display, name: string, s: int, kind: int)
{
	r := Rect((0, 0), (s, s));
	m := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	i := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	if(m == nil || i == nil)
		return;
	w := d.white;
	c := Point(s/2, s/2);
	th := u;		# line radius: strokes of 1+2*th pixels
	ring := u-1;
	q := s/4;
	case kind {
	Choice =>
		m.ellipse(c, s/2-1, s/2-1, ring, w, (0, 0));
	Chosen =>
		m.ellipse(c, s/2-1, s/2-1, ring, w, (0, 0));
		m.fillellipse(c, s/2-4*u, s/2-4*u, w, (0, 0));
	More =>
		m.line((c.x-q/2, c.y-q-q/2), (c.x+q/2, c.y), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((c.x+q/2, c.y), (c.x-q/2, c.y+q+q/2), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	'b' =>
		m.line((c.x+q/2, c.y-q-q/2), (c.x-q/2, c.y), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((c.x-q/2, c.y), (c.x+q/2, c.y+q+q/2), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	'u' =>
		m.fillpoly(array[] of {Point(c.x, q), Point(s-q/2, s-q), Point(q/2, s-q)}, ~0, w, (0, 0));
	'd' =>
		m.fillpoly(array[] of {Point(q/2, q), Point(s-q/2, q), Point(c.x, s-q)}, ~0, w, (0, 0));
	'x' =>
		m.line((q, q), (s-q, s-q), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((s-q, q), (q, s-q), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	}
	tkcmd("image create bitmap "+name);
	tk->putimage(t, name, i, m);
}

hline(w: string)
{
	tkcmd("frame "+w+" -height 1 -bg "+ink);
}

vline(w: string)
{
	tkcmd("frame "+w+" -width 1 -bg "+ink);
}

# what is going on, in a box over the page; the check and the catalog can
# be given up, what writes to the flash cannot
header(s: string)
{
	button := "";
	if(busy == "check" || busy == "catalog")
		button = "Stop";
	showbox(s, button, "back");
}

showbox(s, button, c: string)
{
	r := tk->rect(t, ".", Tk->Border);
	if(typing())
		r.max.y -= r.dy()/2;	# the keyboard is there
	pageui->box(t, r, s, button, "cmd", c);
	boxed = 1;
}

# the box after a page is drawn: an error to read, or none
endbox()
{
	if(msg != "")
		showbox(msg, "OK", "ok");
	else if(boxed && busy == ""){
		pageui->unbox(t);
		boxed = 0;
	}
}

# what the page shows, so the minute tick redraws the e-ink only on a
# change
statekey(): string
{
	k := page+" "+string first+" "+string pendscale+" "+pendtheme+" "+msg+" "+curzone();
	p := ss->power();
	if(p != nil)
		k += " "+p.profile+" "+string p.cpu;
	k += " "+string ss->sound()+" "+string ss->charge()+" "+ss->battery();
	if(page == "wifi" || page == "home"){
		if(wifi != nil && wifi->present()){
			(up, essid, rssi) := wifi->status();
			k += sys->sprint(" %d %q %s", up, essid, wifi->address());
			if(page == "wifi")
				k += " "+signal(rssi);
		}
	}
	if(svc != nil && (page == "home" || len page >= 3 && page[0:3] == "svc"))
		k += " "+svckey();
	if(page == "home")
		k += " "+btvalue();
	else if(page == "bt" || len page > 4 && page[0:4] == "bdev")
		k += " "+readfile(BleMnt+"/ctl");
	if(page == "about"){
		if(p != nil)
			k += " "+ss->uptime(p.uptime);
		k += " "+netinfo();
		if(sens != nil)
			k += " "+sens.battery+" "+sens.th+" "+sens.imu+" "+sens.rtc+" "+sens.mem;
		k += " "+micdb;
	}else if(len page > 3 && page[0:3] == "zr " && daytime != nil)
		k += " "+string (daytime->now()/60);
	if(page == "clock" || page == "home"){
		st := clockstate();
		k += " "+clockget(st, "synced")+" "+clockget(st, "every")+" "+clockget(st, "error");
	}
	return k;
}

#
# Updates and apps (module/sysupdate.m).  What needs the network runs
# in a worker; its steps go to the header ("Downloading system 35%"),
# and taps wait until it ends (except close and the page turners).
#

# the boot is a trial (os/esp32s3/ota.c), read without loading Sysupdate
ontrial(): int
{
	(nil, l) := sys->tokenize(readfile("/dev/ota"), "\n");
	for(; l != nil; l = tl l)
		if(len hd l > 11 && (hd l)[0:11] == "boot: on tr")
			return 1;
	return 0;
}

updatevalue(): (string, int)
{
	o := upd->ota();
	if(o.trial)
		return ("On trial: tap to keep it", 1);
	if(o.staged)
		return ("Ready: restart to try it", 1);
	if(rel != nil && upd->newer(rel, o))
		return (rel.version+" available", 0);
	return (sysversion(o), 0);
}

sysversion(o: ref Sysupdate->Ota): string
{
	if(o.version != nil)
		return o.version;
	if(o.commit != nil)
		return "build "+o.commit;
	return "unknown build";
}

appsvalue(): string
{
	n := len upd->installed();
	case n {
	0 =>	return "Get apps from the catalog";
	1 =>	return "1 installed";
	}
	return string n+" installed";
}

updateitems(): array of ref Item
{
	o := upd->ota();
	l: list of ref Item;
	sub := "";
	if(o.version != nil && o.commit != nil)
		sub = "build "+o.commit;
	l = ref Item("This system: "+sysversion(o), sub, nil, None, 0) :: l;
	if(!o.ok){
		l = ref Item("No updates over the air", "Update by cable (web flasher)", nil, None, 0) :: l;
		return rev(l);
	}
	if(o.trial){
		left := "No deadline";
		if(o.left >= 0)
			left = sys->sprint("Goes back by itself in %d min", (o.left+59)/60);
		l = ref Item("Keep this version", left, "uconfirm", None, 1) :: l;
		l = ref Item("Go back", "Restart into the version before", "urollback", None, 0) :: l;
		return rev(l);
	}
	if(o.staged){
		v := "the new version";
		if(rel != nil)
			v = rel.version;
		l = ref Item("Restart now", "Starts "+v+" on trial; the old one stays as the way back", "ureboot", None, 1) :: l;
		l = ref Item("Cancel", "Stay on this version", "ucancel", None, 0) :: l;
		return rev(l);
	}
	cs := "From github.com/"+Sysupdate->REPO;
	if(relerr != "")
		cs = relerr;
	else if(rel != nil && !upd->newer(rel, o))
		cs = "Up to date ("+rel.version+")";
	else if(rel != nil)
		cs = rel.version+" is out";
	l = ref Item("Check for updates", cs, "ucheck", None, 0) :: l;
	if(rel != nil && upd->newer(rel, o)){
		mb := real (rel.kernel.size + rel.rootfs.size) / (1024.0*1024.0);
		l = ref Item("Install "+rel.version, sys->sprint("%.1f MB, then a restart; settings in /data stay", mb),
			"uinstall", None, 1) :: l;
	}
	return rev(l);
}

appsitems(): array of ref Item
{
	a := upd->installed();
	l: list of ref Item;
	for(i := 0; i < len a; i++){
		sub := a[i].desc;
		if(sub == nil)
			sub = a[i].version;
		l = ref Item(a[i].title, sub, "go app "+a[i].name, More, 0) :: l;
	}
	l = ref Item("Get apps", "The catalog, from GitHub", "go appcat", More, 0) :: l;
	if(sd != nil){
		(nil, line) := sdstate();
		l = ref Item("microSD card", line, "go sd", More, 0) :: l;
	}
	return rev(l);
}

sdstate(): (int, string)
{
	(st, info) := sd->state();
	size := "";
	if(info != nil)
		size = info+"  ·  ";
	case st {
	Sdcard->Mounted =>
		return (st, size+"Apps install here");
	Sdcard->Unmounted =>
		return (st, size+"Ready after a restart");
	Sdcard->Foreign =>
		return (st, size+"Not formatted for apps");
	}
	return (st, "No card");
}

sditems(): array of ref Item
{
	(st, line) := sdstate();
	l: list of ref Item;
	case st {
	Sdcard->Mounted =>
		l = ref Item("Apps and their files", "Installed on the card, in "+Sysupdate->SDAPPDIR, nil, None, 0) ::
			ref Item("In use", line, nil, None, 0) :: nil;
	Sdcard->Unmounted =>
		l = ref Item("Restart", "The card is mounted when the Sticky starts", "sdrestart", None, 1) ::
			ref Item("Formatted for apps", line, nil, None, 0) :: nil;
	Sdcard->Foreign =>
		l = ref Item("Format for apps", "Erases the card", "go sdfmt", More, 0) ::
			ref Item("Card found", line, nil, None, 0) :: nil;
	* =>
		l = ref Item("No card", "Put a microSD card in the slot for big apps such as Chess", nil, None, 0) :: nil;
	}
	return rev(l);
}

appitems(name: string): (string, string, array of ref Item, int)
{
	a := upd->lookup(name);
	if(a == nil)
		return ("Apps", "home", appsitems(), 0);
	if(svc != nil && svc->lookup(name) != nil)
		return (a.title, "apps", array[] of {
			ref Item("Settings", "A service: start, stop and what it needs", "go svc "+name, More, 1),
			ref Item("Version "+a.version, "Installed in "+a.dir, nil, None, 0),
			ref Item("Remove", "Stops it and deletes its files; its settings stay", "aremove "+name, None, 0)}, 0);
	return (a.title, "apps", array[] of {
		ref Item("Open", a.desc, "aopen "+name, None, 1),
		ref Item("Version "+a.version, "Installed in "+a.dir, nil, None, 0),
		ref Item("Remove", "Deletes the app and its files", "aremove "+name, None, 0)}, 0);
}

catitems(): array of ref Item
{
	l: list of ref Item;
	for(i := 0; i < len cat; i++){
		a := cat[i];
		sub := sys->sprint("%d KB", (a.size+1023)/1024);
		if((h := upd->lookup(a.name)) != nil){
			if(h.sha256 == a.sha256)
				sub += "  ·  installed";
			else
				sub += "  ·  update "+a.version;
		}
		if(a.desc != nil)
			sub += "  ·  "+a.desc;
		l = ref Item(a.title, sub, "go capp "+string i, More, 0) :: l;
	}
	if(len cat == 0){
		s := "The catalog is empty";
		if(caterr != "")
			s = caterr;
		l = ref Item("No apps", s, nil, None, 0) :: l;
	}
	l = ref Item("Reload", "Read the catalog again", "areload", None, 0) :: l;
	return rev(l);
}

capppage(i: int): (string, string, array of ref Item, int)
{
	if(i < 0 || i >= len cat)
		return ("Get apps", "apps", catitems(), 0);
	a := cat[i];
	act := "Install";
	if((h := upd->lookup(a.name)) != nil){
		if(h.sha256 == a.sha256)
			act = "Install again";
		else
			act = "Update to "+a.version;
	}
	l: list of ref Item;
	l = ref Item(act, sys->sprint("%d KB into %s", (a.size+1023)/1024, upd->appdir()), "ainstall "+string i, None, 1) :: l;
	if(a.desc != nil)
		l = ref Item(a.title+" "+a.version, a.desc, nil, None, 0) :: l;
	l = ref Item("Full access", "It can do anything you can: get apps you trust", nil, None, 0) :: l;
	if(h != nil)
		l = ref Item("Open", "The installed version", "aopen "+a.name, None, 0) :: l;
	return (a.title, "appcat", rev(l), 0);
}

#
# Services (module/services.m): the packages with a `service' file.
# Each one's page starts and stops it, says whether it starts at boot,
# and lists the settings the package declares, each set on a page with
# an entry over the keyboard (as the Wi-Fi password).
#

svcsvalue(): string
{
	a := svc->all();
	if(len a == 0)
		return "None installed";
	n := 0;
	for(i := 0; i < len a; i++)
		if(svc->running(a[i].name))
			n++;
	if(n == 0)
		return string len a+" installed, none running";
	return string n+" running";
}

svcstate(s: ref Service): string
{
	v := "Stopped";
	if(svc->running(s.name))
		v = "Running";
	if(svc->auto(s))
		v += "  ·  starts at boot";
	return v;
}

svcsitems(): array of ref Item
{
	a := svc->all();
	l: list of ref Item;
	for(i := 0; i < len a; i++)
		l = ref Item(a[i].title, svcstate(a[i]), "go svc "+a[i].name, More, 0) :: l;
	if(len a == 0)
		l = ref Item("No services", "Programs that run in the background, from the catalog", nil, None, 0) :: l;
	if(upd != nil)
		l = ref Item("Get services", "The catalog, from GitHub", "go appcat", More, 0) :: l;
	return rev(l);
}

svcpage(name: string): (string, string, array of ref Item, int)
{
	s := svc->lookup(name);
	if(s == nil)
		return ("Services", "home", svcsitems(), 0);
	l: list of ref Item;
	if(svc->running(name)){
		sub := "Running";
		for(st := svc->status(s); st != nil; st = tl st)
			sub += "  ·  "+hd st;
		l = ref Item("Stop", sub, "sstop "+name, None, 1) :: l;
	}else{
		sub := s.desc;
		if(sub == nil)
			sub = "Stopped";
		l = ref Item("Start", sub, "sstart "+name, None, 1) :: l;
	}
	bs := "Off: it runs only when started here";
	if(svc->auto(s))
		bs = "On: it starts by itself after a restart";
	l = ref Item("Start at boot", bs, "sboot "+name, mark(svc->auto(s)), 0) :: l;
	for(f := s.fields; f != nil; f = tl f){
		v := svc->get(name, (hd f).key);
		if(v == nil){
			v = "Not set";
			if((hd f).required)
				v = "Not set: it does not start without it";
		}else if((hd f).secret)
			v = "Set";
		l = ref Item((hd f).label, v, "go sfield "+name+" "+(hd f).key, More, 0) :: l;
	}
	if(upd != nil)
		l = ref Item("Package", "Version "+s.version+": update or remove", "go app "+name, More, 0) :: l;
	return (s.title, "svcs", rev(l), 0);
}

fieldof(sn, fname: string): ref Services->Field
{
	if(svc == nil || (s := svc->lookup(sn)) == nil)
		return nil;
	for(f := s.fields; f != nil; f = tl f)
		if((hd f).key == fname)
			return hd f;
	return nil;
}

fieldlabel(sn, fname: string): string
{
	if((f := fieldof(sn, fname)) != nil)
		return f.label;
	return fname;
}

# what the minute tick looks at
svckey(): string
{
	k := "";
	a := svc->all();
	for(i := 0; i < len a; i++){
		k += a[i].name+" "+string svc->running(a[i].name)+" "+string svc->auto(a[i]);
		if(page == "svc "+a[i].name)
			for(st := svc->status(a[i]); st != nil; st = tl st)
				k += " "+hd st;
	}
	return k;
}

# a setting's page: an entry over the keyboard, Show (a secret) and Save
fieldbody()
{
	(nil, rest) := split(page);
	(sn, fname) := split(rest);
	f := fieldof(sn, fname);
	secret := f != nil && f.secret;
	cur := "";
	if(svc != nil)
		cur = svc->get(sn, fname);
	hint := "Empty: not set";
	if(secret && cur != nil)
		hint = "It is set: what you type replaces it, empty forgets it";
	rh := 40*u;
	tkcmd("frame .p.r0 -height "+string rh+" -bg "+paper);
	tkcmd("pack propagate .p.r0 0");
	tkcmd("label .p.r0.l -font "+SMALL+" -anchor w -bg "+paper+" -fg "+ink+" -text "+tk->quote(hint));
	show := "";
	if(secret && !showpass)
		show = " -show '*";
	tkcmd("entry .p.r0.e -font "+TITLE+" -bg "+paper+" -fg "+ink+" -borderwidth 1 -relief sunken"+show);
	if(!secret && cur != nil)
		tkcmd(".p.r0.e insert 0 "+tk->quote(cur));
	tkcmd("pack .p.r0.l -side top -fill x -padx "+string (10*u));
	tkcmd("pack .p.r0.e -side top -fill x -padx "+string (10*u));
	tkcmd("bind .p.r0.e <Key-\n> {send cmd ssave}");
	tkcmd("pack .p.r0 -side top -fill x");
	hline(".p.r0s");
	tkcmd("pack .p.r0s -side top -fill x");
	tkcmd("frame .p.r1 -height "+string rh+" -bg "+paper);
	tkcmd("pack propagate .p.r1 0");
	if(secret){
		sv := "Show";
		if(showpass)
			sv = "Hide";
		item(".p.r1.c0", ref Item(sv, "what is typed", "sshow", None, 0), W/2);
		vline(".p.r1.s");
		item(".p.r1.c1", ref Item("Save", "Enter does it too", "ssave", None, 1), W - W/2 - 1);
		tkcmd("pack .p.r1.c0 .p.r1.s -side left -fill y");
		tkcmd("pack .p.r1.c1 -side left -fill both -expand 1");
	}else{
		item(".p.r1.c1", ref Item("Save", "Enter does it too", "ssave", None, 1), W);
		tkcmd("pack .p.r1.c1 -side left -fill both -expand 1");
	}
	tkcmd("pack .p.r1 -side top -fill x");
	tkcmd("focus .p.r0.e");
	tkclient->wmctl(t, "kbdfocus 1");
}

startwork(what, status: string)
{
	busy = what;
	workgen++;
	header(status);
	pidc := chan of int;
	spawn worker(what, workgen, pidc);
	workpid = <-pidc;
}

cancelwork()
{
	fd := sys->open("/prog/"+string workpid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
	workgen++;
	busy = "";
}

worker(what: string, gen: int, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	(w, arg) := split(what);
	e: string;
	case w {
	"check" =>
		(r, re) := upd->latest();
		if(re == nil)
			rel = r;
		e = re;
	"install" =>
		e = upd->install(rel, progc);
	"catalog" =>
		(c, ce) := upd->catalog();
		cat = c;
		caterr = "";
		if(ce != nil)
			caterr = ce;
		if(len c > 0)
			ce = nil;	# what came is shown; the rest says why in the list
		e = ce;
	"app" =>
		i := int arg;
		if(i >= 0 && i < len cat)
			e = upd->addapp(cat[i], progc);
	"sdformat" =>
		pc := chan of int;
		spawn fmtprogress(pc);
		e = sd->format(pc);
		pc <-= -1;
	"csync" =>
		# the write returns when the service has the answer, or gave up
		fd := sys->open(Timesync, Sys->OWRITE);
		if(fd == nil || sys->fprint(fd, "sync") < 0)
			e = sys->sprint("%r");
	}
	donec <-= (string gen+" "+what, e);
}

# the card's percentage, from kfs's ream, in the header
fmtprogress(pc: chan of int)
{
	last := -1;
	while((p := <-pc) >= 0)
		if(p != last){
			last = p;
			progc <-= sys->sprint("Formatting the card... %d%%", p);
		}
}

workdone(what, e: string)
{
	(g, w0) := split(what);
	if(int g != workgen)
		return;		# given up with Back
	what = w0;
	busy = "";
	(w, arg) := split(what);
	case w {
	"check" =>
		relerr = "";
		if(e != nil)
			relerr = e;
	"install" =>
		if(e == nil)
			first = 0;
	"app" =>
		i := int arg;
		if(e == nil && i >= 0 && i < len cat){
			page = "app "+cat[i].name;
			first = 0;
		}
	"sdformat" =>
		# only the boot mounts the card (sdcard.m)
		if(e == nil){
			header("Restarting...");
			e = reboot();
		}
	}
	if(e != nil)
		msg = e;
	sys->print("virgil: %s done: %s\n", what, e);
	render();
}

#
# Little helpers
#

joinw(l: list of string): string
{
	s := "";
	for(; l != nil; l = tl l){
		if(s != "")
			s += " ";
		s += hd l;
	}
	return s;
}

split(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == ' ')
			return (s[0:i], s[i+1:]);
	return (s, "");
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[4096] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

trim(s: string): string
{
	while(s != nil && (s[len s-1] == ' ' || s[len s-1] == '\n'))
		s = s[0:len s-1];
	return s;
}

member(s: string, l: list of string): int
{
	for(; l != nil; l = tl l)
		if(hd l == s)
			return 1;
	return 0;
}

rev(l: list of ref Item): array of ref Item
{
	n := len l;
	a := array[n] of ref Item;
	for(; l != nil; l = tl l)
		a[--n] = hd l;
	return a;
}

revs(l: list of string): list of string
{
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

tkcmd(s: string): string
{
	r := tk->cmd(t, s);
	if(r != nil && r[0] == '!')
		sys->print("virgil: tk error %s on %s\n", r, s);
	return r;
}
