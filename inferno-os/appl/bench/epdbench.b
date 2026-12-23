implement Epdbench;

#
# epdbench -- a fixed drawing workload for the e-ink panel.
#
# The init of an image built by scripts/epdbench.sh: no wm, no toolbar
# clock, no network, nothing else that draws.  It sets the screen scale and
# the power profile, binds #i, and then draws the same scenes at the same
# times on every run, straight on the screen image.  The kernel logs each
# refresh ("epd: r#N ...") and scripts/epdstats.py compares two logs.
#
# The scenes, in each round (what each one asks of os/reterminal-sticky/epd.c):
#
#	page	5 pages of text		large black and white partials
#	type	12 letters, one by one	small partials
#	menu	5 times open and close	a quarter of the screen
#	burst	40 lines, 50 ms apart	flushes merged into one image
#	grey	3 grey bars		dithered partials
#	same	3 times the same page	no refresh at all
#	quiet	nothing drawn		the clean of a quiet screen
#	clean	/dev/epdctl clean	a grey full
#
# The steps follow a clock of their own, not the end of the refreshes, so
# a slower kernel gets the same drawings at the same moments.
#
include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Font, Image, Point, Rect: import draw;

Epdbench: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

# set by scripts/epdbench.sh
Scale: con 2;
Rounds: con 3;
Profile: con "balanced";
Conf: con "flags=unknown";

Version: con 1;		# of the scenes: a change here makes old logs incomparable

Slow: con 3000;		# ms: a grey full and its wait fit in it
Fast: con 1500;		# ms: a partial does

disp: ref Display;
img: ref Image;
font: ref Font;
bg, fg, grey: ref Image;
when: int;		# ms: when the next step starts

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	sys->print("epdbench: conf v=%d rounds=%d %s\n", Version, Rounds, Conf);

	if(write("/dev/epdctl", "scale "+string Scale) < 0 ||
	    write("/dev/power", Profile) < 0 ||
	    sys->bind("#i", "/dev", Sys->MAFTER) < 0){
		sys->print("epdbench: failed setup: %r\n");
		return;
	}
	disp = Display.allocate(nil);
	if(disp == nil){
		sys->print("epdbench: failed no display: %r\n");
		return;
	}
	img = disp.image;
	font = Font.open(disp, "*default*");
	bg = disp.white;
	fg = disp.black;
	grey = disp.rgb(16r80, 16r80, 16r80);
	if(font == nil || grey == nil){
		sys->print("epdbench: failed no font: %r\n");
		return;
	}

	# the first image of a boot is a grey full: not part of the workload
	page(0);
	flush();
	when = sys->millisec();
	pause(2*Slow);

	sys->print("epdbench: run v=%d scale=%d screen=%dx%d %s\n", Version, Scale,
		img.r.dx(), img.r.dy(), first(read("/dev/power")));
	sys->print("epdbench: panel %s\n", words(read("/dev/epdctl")));
	sys->print("epdbench: battery %s\n", first(read("/dev/battery")));
	for(i := 0; i < Rounds; i++)
		round(i);
	sys->print("epdbench: end\n");
}

round(n: int)
{
	step(n, "page");
	for(i := 1; i <= 5; i++){
		page(i);
		flush();
		pause(Slow);
	}

	step(n, "type");
	r := img.r;
	line := Rect((r.min.x, r.max.y - 2*font.height), r.max);
	img.draw(line, bg, nil, (0, 0));
	p := Point(line.min.x + 4, line.min.y + font.height/2);
	for(i = 0; i < 12; i++){
		p = img.text(p, fg, (0, 0), font, "abcdefghijkl"[i:i+1]);
		flush();
		pause(Fast);
	}

	step(n, "menu");
	m := Rect((r.min.x, r.min.y + r.dy()/2), (r.min.x + r.dx()/2, r.max.y));
	for(i = 0; i < 5; i++){
		img.draw(m, bg, nil, (0, 0));
		img.border(m, 2, fg, (0, 0));
		text(m.inset(6), i+1);
		flush();
		pause(Fast);
		page(5);
		flush();
		pause(Fast);
	}

	step(n, "burst");
	img.draw(r, bg, nil, (0, 0));
	for(i = 0; i < 40; i++){
		y := r.min.y + (i+1)*r.dy()/42;
		img.draw(Rect((r.min.x+4, y), (r.max.x-4, y+1)), fg, nil, (0, 0));
		flush();
		pause(50);
	}
	pause(Slow);

	step(n, "grey");
	for(i = 0; i < 3; i++){
		y := r.min.y + i*r.dy()/3;
		img.draw(Rect((r.min.x, y), (r.max.x, y + r.dy()/6)), grey, nil, (0, 0));
		flush();
		pause(Slow);
	}

	page(6);
	flush();
	pause(Slow);
	step(n, "same");
	for(i = 0; i < 3; i++){
		page(6);
		flush();
		pause(Fast);
	}

	step(n, "quiet");
	pause(2*Slow);

	step(n, "clean");
	write("/dev/epdctl", "clean");
	page(7);
	flush();
	pause(2*Slow);
}

step(n: int, name: string)
{
	sys->print("epdbench: step round=%d name=%s\n", n+1, name);
}

page(n: int)
{
	img.draw(img.r, bg, nil, (0, 0));
	text(img.r.inset(4), n);
}

# lines of text from edge to edge, different for each n
text(r: Rect, n: int)
{
	words := array[] of {
		"charon", "styx", "limbo", "inferno", "dis", "lethe", "virgil", "acheron",
	};
	k := n*3;
	for(y := r.min.y; y + font.height <= r.max.y; y += font.height){
		s := string (n*100 + k);
		while(font.width(s + " " + words[k % len words]) <= r.dx())
			s += " " + words[k++ % len words];
		k += n + 1;
		img.text((r.min.x, y), fg, (0, 0), font, s);
	}
}

flush()
{
	img.flush(Draw->Flushnow);
}

# until ms after the last pause ended
pause(ms: int)
{
	when += ms;
	if((d := when - sys->millisec()) > 0)
		sys->sleep(d);
}

write(f, s: string): int
{
	fd := sys->open(f, Sys->OWRITE);
	if(fd == nil)
		return -1;
	return sys->fprint(fd, "%s", s);
}

read(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return "none";
	b := array[512] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return "none";
	return string b[0:n];
}

first(s: string): string
{
	(nil, l) := sys->tokenize(s, "\n");
	if(l == nil)
		return "none";
	return hd l;
}

# the lines of s in one
words(s: string): string
{
	(nil, l) := sys->tokenize(s, "\n");
	o := "";
	for(; l != nil; l = tl l)
		o += hd l + "; ";
	return o;
}
