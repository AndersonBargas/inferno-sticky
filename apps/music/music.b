implement Music;

#
# Music: plays the MP3 files of a folder through an audio output that can
# be chosen: the computer's speakers when the Sticky runs under cpu (the
# emu's /dev/audio, at /n/client/dev/audio), or any audio file mounted
# under /n.  The Sticky has no speaker of its own, and its radio does
# Bluetooth LE only, which carries no audio (docs/ble.md).
#
#	wm/music [folder]
#
# The folder defaults to /data/music or the first /n/client/usr/*/music.
# Tap a track to play it; the next one follows.
#

include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
include "tk.m";
	tk: Tk;
include "tkclient.m";
	tkclient: Tkclient;
include "play.m";
	play: Play;

Music: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

t: ref Tk->Toplevel;
tracks: array of string;
dir := "";
cur := -1;
playing := 0;
paused := 0;
mono := 0;
sinks: list of (string, string);
sink := "";
sinkname := "";
every := 1;	# seconds between position updates on the screen

cfg := array[] of {
	"frame .b",
	"button .b.prev -text {<<} -command {send cmd prev}",
	"button .b.play -text Play -width 6w -command {send cmd play}",
	"button .b.next -text {>>} -command {send cmd next}",
	"button .b.stop -text Stop -command {send cmd stop}",
	"checkbutton .b.mono -text Mono -variable mono -command {send cmd mono}",
	"pack .b.prev .b.play .b.next .b.stop -side left -fill x -expand 1",
	"pack .b.mono -side left",
	"frame .o",
	"label .o.l -text {Out:}",
	"button .o.out -text {none} -command {send cmd out}",
	"pack .o.l -side left",
	"pack .o.out -side left -fill x -expand 1",
	"frame .d",
	"entry .d.e -width 10w",
	"button .d.open -text Open -command {send cmd open}",
	"pack .d.e -side left -fill x -expand 1",
	"pack .d.open -side left",
	"bind .d.e <Key-\n> {send cmd open}",
	"frame .f",
	"scrollbar .f.s -command {.f.l yview}",
	"listbox .f.l -yscrollcommand {.f.s set} -height 5h",
	"pack .f.s -side left -fill y",
	"pack .f.l -side left -fill both -expand 1",
	"bind .f.l <ButtonRelease-1> {send cmd pick}",
	"label .s -text {} -anchor w",
	"pack .Wm_t -fill x",
	"pack .b .o .d -fill x",
	"pack .s -fill x",
	"pack .f -fill both -expand 1",
	"pack propagate . 0",
};

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "music: no window context\n");
		raise "fail:no context";
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	play = load Play Play->PATH;
	if(play == nil){
		sys->fprint(sys->fildes(2), "music: cannot load %s: %r\n", Play->PATH);
		raise "fail:load";
	}
	err := play->init();
	if(err != nil){
		sys->fprint(sys->fildes(2), "music: %s\n", err);
		raise "fail:init";
	}
	tkclient->init();
	sys->pctl(Sys->NEWPGRP, nil);

	menubut: chan of string;
	(t, menubut) = tkclient->toplevel(ctxt, nil, "Music", Tkclient->Appl);
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	for(i := 0; i < len cfg; i++)
		tk->cmd(t, cfg[i]);
	# the panel redraws slowly: the position moves every 5 s there
	r := ctxt.display.image.r;
	w := r.max.x - r.min.x;
	h := r.max.y - r.min.y;
	if(w <= 800){
		every = 5;
		tk->cmd(t, ". configure -width " + string (w - 4) + " -height " + string (h - 44));
	}else
		tk->cmd(t, ". configure -width 480 -height 400");

	argv = tl argv;
	if(argv != nil)
		dir = hd argv;
	else
		dir = defdir();
	tk->cmd(t, ".d.e insert 0 '" + dir);
	scan();
	findsinks();
	tk->cmd(t, "update");
	tkclient->onscreen(t, nil);
	tkclient->startinput(t, "kbd" :: "ptr" :: nil);

	ev := chan of string;
	for(;;) alt{
	s := <-t.ctxt.kbd =>
		tk->keyboard(t, s);
	s := <-t.ctxt.ptr =>
		tk->pointer(t, *s);
	s := <-t.ctxt.ctl or
	s = <-t.wreq =>
		tkclient->wmctl(t, s);
	m := <-menubut =>
		if(m == "exit"){
			play->stop();
			return;
		}
		tkclient->wmctl(t, m);
	c := <-cmd =>
		command(c, ev);
	e := <-ev =>
		event(e, ev);
	}
}

defdir(): string
{
	if(isdir("/data/music"))
		return "/data/music";
	fd := sys->open("/n/client/usr", Sys->OREAD);
	if(fd != nil){
		(n, d) := sys->dirread(fd);
		for(i := 0; i < n; i++){
			p := "/n/client/usr/" + d[i].name + "/music";
			if(isdir(p))
				return p;
		}
	}
	return "/data/music";
}

isdir(p: string): int
{
	(ok, d) := sys->stat(p);
	return ok >= 0 && (d.mode & Sys->DMDIR);
}

ismp3(s: string): int
{
	n := len s;
	if(n < 4)
		return 0;
	e := s[n-4:];
	return e == ".mp3" || e == ".MP3" || e == ".Mp3";
}

# the folder's MP3 files, and those one folder down (albums)
scan()
{
	l: list of string;
	fd := sys->open(dir, Sys->OREAD);
	if(fd != nil){
		for(;;){
			(n, d) := sys->dirread(fd);
			if(n <= 0)
				break;
			for(i := 0; i < n; i++){
				if(d[i].mode & Sys->DMDIR){
					sfd := sys->open(dir + "/" + d[i].name, Sys->OREAD);
					if(sfd == nil)
						continue;
					for(;;){
						(m, sd) := sys->dirread(sfd);
						if(m <= 0)
							break;
						for(j := 0; j < m; j++)
							if(ismp3(sd[j].name))
								l = d[i].name + "/" + sd[j].name :: l;
					}
				}else if(ismp3(d[i].name))
					l = d[i].name :: l;
			}
		}
	}
	tracks = array[len l] of string;
	for(i := 0; l != nil; l = tl l)
		tracks[i++] = hd l;
	# insertion sort: a folder holds tens of tracks, not thousands
	for(i = 1; i < len tracks; i++){
		s := tracks[i];
		for(j := i; j > 0 && tracks[j-1] > s; j--)
			tracks[j] = tracks[j-1];
		tracks[j] = s;
	}
	tk->cmd(t, ".f.l delete 0 end");
	for(i = 0; i < len tracks; i++)
		tk->cmd(t, ".f.l insert end '" + tracks[i]);
	cur = -1;
	if(fd == nil)
		status(sys->sprint("cannot open %s: %r", dir));
	else if(len tracks == 0)
		status("no MP3 files in " + dir);
	else
		status(sys->sprint("%d tracks", len tracks));
}

findsinks()
{
	sinks = play->sinks();
	sink = sinkname = "";
	if(sinks != nil)
		(sink, sinkname) = hd sinks;
	showsink();
}

showsink()
{
	if(sink == "")
		tk->cmd(t, ".o.out configure -text {none (use cpu)}");
	else
		tk->cmd(t, ".o.out configure -text '" + sinkname);
}

nextsink()
{
	sinks = play->sinks();
	if(sinks == nil){
		sink = sinkname = "";
		showsink();
		return;
	}
	l := sinks;
	for(; l != nil; l = tl l)
		if((hd l).t0 == sink)
			break;
	if(l == nil || tl l == nil)
		(sink, sinkname) = hd sinks;
	else
		(sink, sinkname) = hd tl l;
	showsink();
}

status(s: string)
{
	tk->cmd(t, ".s configure -text '" + s);
	tk->cmd(t, "update");
}

name(i: int): string
{
	s := tracks[i];
	for(j := len s - 1; j >= 0; j--)
		if(s[j] == '/')
			return s[j+1:len s - 4];
	return s[0:len s - 4];
}

start(i: int, ev: chan of string)
{
	if(i < 0 || i >= len tracks)
		return;
	if(sink == ""){
		findsinks();
		if(sink == ""){
			status("no audio output: run the Sticky under cpu from the computer");
			return;
		}
	}
	cur = i;
	tk->cmd(t, ".f.l selection clear 0 end; .f.l selection set " + string i + "; .f.l see " + string i);
	err := play->start(dir + "/" + tracks[i], sink, mono, ev);
	if(err != nil){
		playing = 0;
		status(err);
		return;
	}
	playing = 1;
	paused = 0;
	tk->cmd(t, ".b.play configure -text Pause");
	status(name(i));
}

stopped()
{
	playing = paused = 0;
	tk->cmd(t, ".b.play configure -text Play");
}

command(c: string, ev: chan of string)
{
	case c {
	"play" =>
		if(!playing){
			i := cur;
			if(i < 0)
				i = selected();
			if(i < 0)
				i = 0;
			start(i, ev);
		}else if(paused){
			play->pause(0);
			paused = 0;
			tk->cmd(t, ".b.play configure -text Pause; update");
		}else{
			play->pause(1);
			paused = 1;
			tk->cmd(t, ".b.play configure -text Play; update");
		}
	"stop" =>
		play->stop();
		stopped();
		status("stopped");
	"next" =>
		if(cur + 1 < len tracks)
			start(cur + 1, ev);
	"prev" =>
		if(cur > 0)
			start(cur - 1, ev);
		else if(cur == 0)
			start(0, ev);
	"pick" =>
		i := selected();
		if(i >= 0 && i != cur)
			start(i, ev);
	"out" =>
		nextsink();
		if(playing)
			start(cur, ev);
	"mono" =>
		mono = int tk->cmd(t, "variable mono");
		play->setmono(mono);
	"open" =>
		play->stop();
		stopped();
		dir = tk->cmd(t, ".d.e get");
		while(len dir > 1 && dir[len dir - 1] == '/')
			dir = dir[0:len dir - 1];
		scan();
	}
}

selected(): int
{
	s := tk->cmd(t, ".f.l curselection");
	if(s == "" || s[0] == '!')
		return -1;
	return int s;
}

event(e: string, ev: chan of string)
{
	if(e == "done"){
		if(cur + 1 < len tracks)
			start(cur + 1, ev);
		else{
			play->stop();
			stopped();
			status("end of the list");
		}
	}else if(e == "mono"){
		mono = 1;
		tk->cmd(t, ".b.mono select; update");
		status(name(cur) + " (mono: the CPU could not keep up)");
	}else if(len e > 4 && e[0:4] == "err "){
		play->stop();
		stopped();
		status(e[4:]);
	}else if(len e > 4 && e[0:4] == "pos "){
		sec := int e[4:];
		if(sec % every == 0 && cur >= 0)
			status(sys->sprint("%s  %d:%02d", name(cur), sec/60, sec%60));
	}
}
