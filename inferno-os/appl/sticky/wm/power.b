implement Power;

#
# wm/power -- what the Power key does in the window system.
#
#   wm/power -d   the daemon the toolbar starts at boot: reads
#                 /dev/powerkey and, for each line,
#                   hold   (Power held 4 s) opens the power menu;
#                   sleep  (a short press, the autosleep or a scheduled
#                          sleep) shows the sleep screen, then sleeps;
#                   battery  (the battery is empty: the kernel turns the
#                          device off in 5 s) says so on the screen, which
#                          the e-ink keeps with no power;
#                   batteryok  (the power did not go: the cable is in)
#                          takes that screen away.
#   wm/power      opens the power menu now.
#   wm/power -s   sleeps now, with the sleep screen.
#
# The menu: Sleep now, Sleep in... (5, 15, 30, 60 min), Wake in...
# (30 min, 1, 2, 8 h), Restart.  The schedules are the kernel's
# (`sleepin' and `wakein' in /dev/power), so they hold while no window is
# open, and the menu shows what is set.
#
# The sleep screen is the InfernoOS emblem and its words: a mask in the
# panel's 4 tones per scale (/icons/sleep-<k>.bit, scripts/sleepscreen.py)
# painted in the theme's ink on its paper, or, with sleepscreen=dark in
# /data/config (Virgil, Sleep screen), in its paper on its ink, over the
# whole screen.  The e-ink keeps it while the device sleeps.  It goes
# when the device wakes.
#
# Made for a finger: the menu is a grid of big buttons over the whole
# screen above the wm bar, at both scales.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Image, Point, Rect: import draw;

include "tk.m";
	tk: Tk;

include "sysset.m";

include "tkclient.m";
	tkclient: Tkclient;

Power: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Bar: con 32;			# wm's toolbar
EpdWait: con 2500;		# ms for the panel to show the screen before the sleep

menuopen := 0;
asleep := 0;
empty: chan of int;		# the battery screen is up: a send takes it away

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "power: no window context\n");
		raise "fail:bad context";
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	if(tk == nil || tkclient == nil){
		sys->fprint(sys->fildes(2), "power: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	tkclient->init();
	if(argv != nil)
		argv = tl argv;
	if(argv != nil && hd argv == "-d"){
		daemon(ctxt);
		return;
	}
	if(argv != nil && hd argv == "-s"){
		sleepnow(ctxt);
		return;
	}
	menu(ctxt);
}

#
# The daemon
#

daemon(ctxt: ref Draw->Context)
{
	sys->pctl(Sys->NEWPGRP, nil);
	fd := sys->open("/dev/powerkey", Sys->OREAD);
	if(fd == nil){
		sys->fprint(sys->fildes(2), "power: /dev/powerkey: %r\n");
		return;
	}
	sys->print("power: daemon up\n");
	buf := array[32] of byte;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0){
			sys->fprint(sys->fildes(2), "power: /dev/powerkey: %r\n");
			return;
		}
		(nil, words) := sys->tokenize(string buf[0:n], " \t\n");
		for(; words != nil; words = tl words)
			case hd words {
			"hold" =>
				sys->print("power: hold (menu %d asleep %d)\n", menuopen, asleep);
				if(!menuopen && !asleep)
					spawn guardmenu(ctxt);
			"sleep" =>
				if(!asleep)
					spawn guardsleep(ctxt);
			"battery" =>
				if(empty == nil){
					empty = chan of int;
					spawn guardempty(ctxt, empty);
				}
			"batteryok" =>
				if(empty != nil){
					empty <-= 1;
					empty = nil;
				}
			}
	}
}

# A window the wm cannot make (out of memory: the Sticky's PSRAM all
# reserved) raises in the menu or the sleep screen.  Without these the
# flag stayed set and every later hold was ignored until a restart; and
# a short press still sleeps, without its screen.
guardmenu(ctxt: ref Draw->Context)
{
	{
		menu(ctxt);
	}exception e{
	"*" =>
		sys->print("power: menu failed: %s\n", e);
		t = nil;
		menuopen = 0;
	}
}

guardsleep(ctxt: ref Draw->Context)
{
	{
		sleepnow(ctxt);
	}exception e{
	"*" =>
		sys->print("power: sleep screen failed: %s; sleeping without it\n", e);
		sleeplog("sleep");
		if((err := ctl("/dev/power", "sleep")) != nil)
			sys->fprint(sys->fildes(2), "power: sleep: %s\n", err);
		sleeplog("woke");
		asleep = 0;
	}
}

guardempty(ctxt: ref Draw->Context, done: chan of int)
{
	{
		batteryempty(ctxt, done);
	}exception e{
	"*" =>
		sys->print("power: battery screen failed: %s\n", e);
		<-done;
	}
}

# The last thing on the glass before the power goes.
batteryempty(ctxt: ref Draw->Context, done: chan of int)
{
	sys->print("power: battery screen\n");
	hidekbd();
	w := fullscreen(ctxt, "Battery");
	font := "/fonts/lucidasans/boldlatin1.8.font";
	if(w.screenr.dx() >= 600)
		font = "/fonts/lucidasans/boldlatin1.13.font";
	tkcmd(w, "frame .f");
	tkcmd(w, "label .f.a -font "+font+" -text {Battery empty}");
	tkcmd(w, "label .f.b -font "+font+" -text {Connect the charger, then press Power.}");
	tkcmd(w, "pack .f.a .f.b -side top -pady 8");
	tkcmd(w, "pack .f -expand 1");
	tkcmd(w, "update");
	ctl("/dev/epdctl", "clean grey");
	tkclient->onscreen(w, "exact");
	stop := chan of int;
	spawn tkclient->handler(w, stop);
	<-done;
	stop <-= 1;
	tkcmd(w, "destroy .");
}

# a window without a frame over the whole screen, not shown yet
fullscreen(ctxt: ref Draw->Context, name: string): ref Tk->Toplevel
{
	(w, nil) := tkclient->toplevel(ctxt, "", name, Tkclient->Plain);
	r := w.screenr;
	tkcmd(w, ". configure -bd 0 -width "+string r.dx()+" -height "+string r.dy()+
		" -x "+string r.min.x+" -y "+string r.min.y);
	tkcmd(w, "pack propagate . 0");
	return w;
}

#
# The sleep screen
#

sleepnow(ctxt: ref Draw->Context)
{
	if(asleep)
		return;
	asleep = 1;
	hidekbd();
	t = fullscreen(ctxt, "Sleep");
	r := t.screenr;
	k := 1;
	if(r.dx() >= 600)
		k = 2;
	(paper, ink) := colours(t);
	if(savedsleep() == "dark")
		(paper, ink) = (ink, paper);
	mask := t.display.open(sys->sprint("/icons/sleep-%d.bit", k));
	sys->print("power: sleep screen %dx%d k=%d paper=%.8ux ink=%.8ux mask=%d\n",
		r.dx(), r.dy(), k, paper, ink, mask != nil);
	if(mask == nil){
		tkcmd(t, "label .l -borderwidth 0 -text zZz");
		tkcmd(t, "pack .l -expand 1 -fill both");
	}
	tkcmd(t, "update");
	# a flashing full refresh for the picture, as e-readers do: the
	# partials' residue does not stay on the glass while it sleeps,
	# and it is the refresh that shows the 4 tones
	ctl("/dev/epdctl", "clean grey");
	tkclient->onscreen(t, "exact");
	if(mask != nil && paint(t.image, mask, paper, ink))
		ctl("/dev/epdctl", "clean grey");	# if the empty window was already shown
	tkclient->startinput(t, "ptr"::nil);
	stop := chan of int;
	spawn tkclient->handler(t, stop);

	sys->sleep(EpdWait);		# the panel shows it before the sleep
	sleeplog("sleep");
	if((err := ctl("/dev/power", "sleep")) != nil)
		sys->fprint(sys->fildes(2), "power: sleep: %s\n", err);
	sleeplog("woke");
	stop <-= 1;
	tkcmd(t, "destroy .");
	t = nil;
	asleep = 0;
}

# The wm keeps the docked on-screen keyboard above every window, the
# sleep screen too: close it first.  wm/keyboard serves /chan/keyboard
# while it runs (the toolbar starts both it and this daemon, so the
# file is in our namespace); "hide" there ends it and the wm takes the
# dock back.  Not running: nothing to do.
hidekbd()
{
	fd := sys->open("/chan/keyboard", Sys->OWRITE);
	if(fd == nil)
		return;
	sys->fprint(fd, "hide");
	fd = nil;
	for(i := 0; i < 20; i++){	# up to 1 s for it to go
		(ok, nil) := sys->stat("/chan/keyboard");
		if(ok < 0)
			break;
		sys->sleep(50);
	}
}

# The sleep screen straight on the window.  It used to be a copy of the
# screen shown by a label, and at 1x (800x480) the label came up empty:
# the screen slept on blank paper (seen in QEMU).  The mask has the
# paper at its highest value and the ink at 0, so the window is filled
# with ink and the paper goes through the mask.
paint(win: ref Image, mask: ref Image, paper, ink: int): int
{
	if(win == nil)
		return 0;
	d := win.display;
	win.draw(win.r, d.color(ink), nil, Point(0, 0));
	# centred: the mask is the size of the screen at its scale
	o := Point((win.r.dx() - mask.r.dx())/2, (win.r.dy() - mask.r.dy())/2);
	win.draw(mask.r.addpt(win.r.min.add(o)), d.color(paper), mask, mask.r.min);
	win.flush(Draw->Flushnow);
	return 1;
}

# sleepscreen= in /data/config: "light" (nil, the default) or "dark"
savedsleep(): string
{
	ss := load Sysset Sysset->PATH;
	if(ss == nil)
		return nil;
	ss->init();
	return ss->get("sleepscreen");
}

# paper and ink of the theme, as Draw colours, from a probe widget
colours(t: ref Tk->Toplevel): (int, int)
{
	tkcmd(t, "label .probe");
	bg := rgba(tkcmd(t, ".probe cget -bg"), int 16rFFFFFFFF);
	fg := rgba(tkcmd(t, ".probe cget -fg"), int 16r000000FF);
	tkcmd(t, "destroy .probe");
	return (bg, fg);
}

rgba(s: string, def: int): int
{
	case s {
	"white" =>	return int 16rFFFFFFFF;
	"black" =>	return int 16r000000FF;
	}
	if(len s != 7 && len s != 9 || s[0] != '#')
		return def;
	v := 0;
	for(i := 1; i < len s; i++){
		c := s[i];
		case c {
		'0' to '9' =>	c -= '0';
		'a' to 'f' =>	c -= 'a' - 10;
		'A' to 'F' =>	c -= 'A' - 10;
		* =>	return def;
		}
		v = (v << 4) | c;
	}
	if(len s == 7)
		v = (v << 8) | 16rFF;
	return v;
}

#
# The menu
#

t: ref Tk->Toplevel;
page := "home";
TITLE, BIG: string;

menu(ctxt: ref Draw->Context)
{
	if(menuopen)
		return;
	menuopen = 1;
	(top, nil) := tkclient->toplevel(ctxt, "", "Power", Tkclient->Plain);
	t = top;
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	r := t.screenr;
	W := r.dx();
	H := r.dy() - Bar;
	# as Virgil: the 1x scale (800x480) gets the fonts twice the size
	if(W >= 600){
		TITLE = "/fonts/lucidasans/boldlatin1.13.font";
		BIG = "/fonts/lucidasans/boldlatin1.13.font";
	}else{
		TITLE = "/fonts/lucidasans/boldlatin1.8.font";
		BIG = "/fonts/lucidasans/boldlatin1.8.font";
	}
	tkcmd(t, ". configure -bd 0 -width "+string W+" -height "+string H+
		" -x "+string r.min.x+" -y "+string r.min.y);
	tkcmd(t, "pack propagate . 0");
	page = "home";
	drawn = 0;
	render();
	tkclient->onscreen(t, "exact");
	tkclient->startinput(t, "kbd"::"ptr"::nil);

	for(;;) alt {
	s := <-t.ctxt.kbd =>
		tk->keyboard(t, s);
	s := <-t.ctxt.ptr =>
		tk->pointer(t, *s);
	s := <-t.ctxt.ctl or
	s = <-t.wreq =>
		tkclient->wmctl(t, s);
	c := <-cmd =>
		if(docmd(ctxt, c) == 0){
			tkcmd(t, "destroy .");
			t = nil;
			menuopen = 0;
			return;
		}
	}
}

# a button cell: label and the command it sends
Cell: adt {
	label:	string;
	cmd:	string;
};

cells(): (string, array of Cell)
{
	case page {
	"sleepin" =>
		return ("Sleep in", array[] of {
			Cell("5 minutes", "sleepin 300"),
			Cell("15 minutes", "sleepin 900"),
			Cell("30 minutes", "sleepin 1800"),
			Cell("1 hour", "sleepin 3600"),
			Cell("Not scheduled", "sleepin off"),
			Cell("Back", "go home"),
		});
	"wakein" =>
		return ("Wake in", array[] of {
			Cell("30 minutes", "wakein 1800"),
			Cell("1 hour", "wakein 3600"),
			Cell("2 hours", "wakein 7200"),
			Cell("8 hours", "wakein 28800"),
			Cell("Not scheduled", "wakein off"),
			Cell("Back", "go home"),
		});
	"restart" =>
		return ("Restart now?", array[] of {
			Cell("Restart", "reboot"),
			Cell("Back", "go home"),
		});
	}
	return (status(), array[] of {
		Cell("Sleep now", "now"),
		Cell("Sleep in...", "go sleepin"),
		Cell("Wake in...", "go wakein"),
		Cell("Restart...", "go restart"),
		Cell("Close", "close"),
	});
}

drawn := 0;

render()
{
	if(drawn)
		tkcmd(t, "destroy .p");
	drawn = 1;
	tkcmd(t, "frame .p -bd 0");
	(title, cs) := cells();
	tkcmd(t, "label .p.title -font "+TITLE+" -text {"+title+"}");
	tkcmd(t, "grid .p.title -row 0 -column 0 -columnspan 2 -sticky ew -pady 2");
	for(i := 0; i < len cs; i++){
		w := ".p.b"+string i;
		tkcmd(t, "button "+w+" -font "+BIG+" -bd 2 -text {"+cs[i].label+
			"} -command {send cmd "+cs[i].cmd+"}");
		row := 1 + i/2;
		col := i%2;
		if(i == len cs - 1 && col == 0)
			tkcmd(t, "grid "+w+" -row "+string row+" -column 0 -columnspan 2 -sticky nsew -padx 3 -pady 3");
		else
			tkcmd(t, "grid "+w+" -row "+string row+" -column "+string col+" -sticky nsew -padx 3 -pady 3");
	}
	nrow := 1 + (len cs + 1)/2;
	for(i = 1; i < nrow; i++)
		tkcmd(t, "grid rowconfigure .p "+string i+" -weight 1");
	tkcmd(t, "grid columnconfigure .p 0 -weight 1");
	tkcmd(t, "grid columnconfigure .p 1 -weight 1");
	tkcmd(t, "pack .p -expand 1 -fill both");
	tkcmd(t, "update");
}

# 0: close the menu
docmd(ctxt: ref Draw->Context, c: string): int
{
	(nil, w) := sys->tokenize(c, " ");
	if(w == nil)
		return 1;
	case hd w {
	"close" =>
		return 0;
	"now" =>
		spawn guardsleep(ctxt);
		return 0;
	"go" =>
		if(tl w != nil)
			page = hd tl w;
		render();
	"sleepin" or "wakein" =>
		if((err := ctl("/dev/power", c)) != nil)
			sys->fprint(sys->fildes(2), "power: %s\n", err);
		page = "home";
		render();
	"reboot" =>
		ctl("/dev/epdctl", "reboot");
	}
	return 1;
}

# the home page's title: what is scheduled
status(): string
{
	s := readfile("/dev/power");
	sin := field(s, "sleepin=");
	win := field(s, "wakein=");
	l: list of string;
	if(win > 0)
		l = "wakes in "+span(win) :: l;
	if(sin > 0)
		l = "sleeps in "+span(sin) :: l;
	if(l == nil)
		return "Power";
	r := "Power: "+hd l;
	for(l = tl l; l != nil; l = tl l)
		r += ", "+hd l;
	return r;
}

span(secs: int): string
{
	if(secs < 60)
		return string secs+" s";
	m := (secs + 59)/60;
	if(m < 60)
		return string m+" min";
	return sys->sprint("%d h %02d", m/60, m%60);
}

field(s, key: string): int
{
	for(i := 0; i + len key <= len s; i++)
		if(s[i:i+len key] == key){
			v := 0;
			for(j := i + len key; j < len s && s[j] >= '0' && s[j] <= '9'; j++)
				v = v*10 + s[j] - '0';
			return v;
		}
	return 0;
}

#
# Helpers
#

tkcmd(top: ref Tk->Toplevel, s: string): string
{
	r := tk->cmd(top, s);
	if(r != nil && r[0] == '!')
		sys->print("power: tk error %s on '%s'\n", r, s);
	return r;
}

# /data/sleeplog: one line before each sleep and one after the wake,
# with the /dev/power line (uptime, sleeps, lastwake).  It survives a
# reset, so a sleep with no "woke" after it is a wake that never came.
SleepLogMax: con 8192;

sleeplog(tag: string)
{
	name := "/data/sleeplog";
	(ok, d) := sys->stat(name);
	fd: ref Sys->FD;
	if(ok < 0 || d.length > big SleepLogMax)
		fd = sys->create(name, Sys->OWRITE, 8r664);
	else{
		fd = sys->open(name, Sys->OWRITE);
		if(fd != nil)
			sys->seek(fd, big 0, Sys->SEEKEND);
	}
	if(fd == nil)
		return;
	p := readfile("/dev/power");
	if(p != nil && p[len p - 1] == '\n')
		p = p[0:len p - 1];
	sys->fprint(fd, "%s %s\n", tag, p);
}

ctl(file, s: string): string
{
	fd := sys->open(file, Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("%s: %r", file);
	if(sys->fprint(fd, "%s", s) < 0)
		return sys->sprint("%r");
	return nil;
}

readfile(name: string): string
{
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}
