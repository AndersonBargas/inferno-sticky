implement Kbd;

#
# wm/keyboard -- the Sticky's on-screen keyboard.
#
# A window without a title docked at the bottom of the screen ("dock h"
# to the wm, see appl/sticky/wm/wm.b): it covers the bar, the maximised
# windows shrink to the space above it, and a tap on it types into the
# window that has the focus (the wm forwards "key c" to it) without
# taking the focus away.  The ⌨ button on the toolbar starts it and hides
# it; the ⌨↓ key on the keyboard hides it too.  While it runs it serves
# /chan/keyboard: "toggle" or "hide" there ends it.
#
# Four pages, the same four-row grid, the bottom row always in the same
# place (page key, Ctrl, comma, space, full stop, a second page key, hide):
#
#   abc    q..p / a..l ⌫ / ⇧ z..m ↵      letters (Shift: once; again:
#                                         Caps Lock; again: off)
#   ?123   digits / the shell's symbols  / | < > ; & $ * ' " { } = ( )
#   #+=    brackets and the rest, Esc, Tab, Home/End, PgUp/PgDn and the
#          arrows, laid out as a cursor cross
#   áç     Portuguese accents, ç, ñ, ª º ° € £ « » ¿ ¡ § (Shift works)
#
# Inspired by SolarOS's screen keyboard (letters / Sym / Nav pages); here
# the symbols are ordered by how often the Inferno shell and Limbo use
# them, the navigation keys share the symbols' second page, and there is
# a page for pt-BR.
#
# E-ink rules (docs/ux-design.md): a key acts on release, never on press;
# nothing is drawn for a press (there is no time to show it); the sound
# tick, when the sound is on, is the acknowledgement; the only keys drawn
# reversed are the latched ones (Shift, Caps, Ctrl).  Keys are 40x28
# logical px on the 400x240 screen (8.6 x 6.0 mm), twice that at scale 1.
# Two tones only, so the panel updates it with its fast mono partial.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Font, Image, Point, Rect, Pointer: import draw;

include "tk.m";

include "wmclient.m";
	wmclient: Wmclient;
	Window: import wmclient;

include "keyboard.m";

include "sysset.m";
	ss: Sysset;

Kbd: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# special codes (normal keys carry the rune they send)
Kshift:	con -1;
Kctrl:	con -2;
Kabc:	con -10;
K123:	con -11;
Ksym:	con -12;
Kacc:	con -13;
Khide:	con -20;

Pabc, P123, Psym, Pacc: con iota;

Key: adt {
	label:	string;		# shown (nil: the rune itself)
	code:	int;
	w:	int;		# width in half keys: a row is 20
	icon:	array of string;
};

Rows:	con 4;
RowH:	con 28;		# logical px at scale 2
Halves:	con 20;

pages: array of array of array of ref Key;

win: ref Window;
display: ref Display;
u := 1;			# 2 on the 800x480 logical screen
bigf, smallf: ref Font;
ink, paper: ref Image;
page := Pabc;
shift := 0;		# 0 off, 1 once, 2 Caps Lock
ctrl := 0;
kbh := 0;		# height of the window

# a press: which key, and where it went down
downkey: ref Key;
downpt: Point;

# The key just typed shows in reverse video (white on black) for Flashms,
# so the finger sees what it hit.  Long enough for the e-ink to show it:
# the panel waits ~150 ms of quiet and a partial takes ~0.45 s, so a
# shorter flash would merge with its own undo and never reach the glass.
# Typing is never held back: the next key undoes the last flash at once.
Flashms: con 700;
flashkey: ref Key;
flashgen := 0;
flashc: chan of int;

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "keyboard: no window context\n");
		raise "fail:bad context";
	}
	# whoever starts it, a program's window or the bar, may end before it
	# does: a group of its own, and no copy of their descriptors
	sys->pctl(Sys->NEWPGRP|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	draw = load Draw Draw->PATH;
	wmclient = load Wmclient Wmclient->PATH;
	if(wmclient == nil){
		sys->fprint(sys->fildes(2), "keyboard: cannot load %s: %r\n", Wmclient->PATH);
		raise "fail:bad module";
	}
	wmclient->init();
	ss = load Sysset Sysset->PATH;
	if(ss != nil)
		ss->init();

	ctl := sys->file2chan("/chan", "keyboard");
	if(ctl == nil){
		sys->fprint(sys->fildes(2), "keyboard: cannot make /chan/keyboard: %r\n");
		raise "fail:no chan";
	}

	display = ctxt.display;
	ink = display.black;
	paper = display.white;
	mkpages();

	win = wmclient->window(ctxt, "Keyboard", Wmclient->Plain);
	sr := win.displayr;
	if(sr.dy() >= 480)
		u = 2;
	if(u == 1){
		bigf = Font.open(display, "/fonts/lucidasans/latin1.10.font");
		smallf = Font.open(display, "/fonts/lucidasans/latin1.7.font");
	}else{
		bigf = Font.open(display, "/fonts/lucidasans/latin1.13.font");
		smallf = Font.open(display, "/fonts/lucidasans/latin1.10.font");
	}
	if(bigf == nil)
		bigf = Font.open(display, "*default*");
	if(smallf == nil)
		smallf = bigf;

	kbh = Rows * RowH * u;
	win.reshape(Rect((sr.min.x, sr.max.y - kbh), sr.max));
	win.onscreen("exact");
	win.startinput("ptr" :: nil);
	win.wmctl("dock " + string kbh);
	redraw();

	flashc = chan of int;
	for(;;) alt {
	g := <-flashc =>
		if(g == flashgen && flashkey != nil){
			k := flashkey;
			flashkey = nil;
			drawone(k);
		}
	p := <-win.ctxt.ptr =>
		pointer(p);
	s := <-win.ctl or
	s = <-win.ctxt.ctl =>
		if(s == "exit")
			quit();
		img := win.image;
		win.wmctl(s);
		if(win.image != img)
			redraw();
	(nil, nil, nil, rc) := <-ctl.read =>
		if(rc != nil)
			rc <-= (array of byte "keyboard\n", nil);
	(nil, data, nil, wc) := <-ctl.write =>
		if(wc == nil)
			break;
		wc <-= (len data, nil);
		case string data {
		"toggle" or "toggle\n" or "hide" or "hide\n" =>
			quit();
		}
	}
}

quit()
{
	win.wmctl("dock 0");
	fd := sys->open("/prog/" + string sys->pctl(0, nil) + "/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "killgrp");
	exit;
}

# -- layout ---------------------------------------------------------------

k(s: string): ref Key
{
	return ref Key(nil, s[0], 2, nil);
}

kw(label: string, code, w: int): ref Key
{
	return ref Key(label, code, w, nil);
}

ki(icon: array of string, code, w: int): ref Key
{
	return ref Key(nil, code, w, icon);
}

row(s: string): array of ref Key
{
	a := array[len s] of ref Key;
	for(i := 0; i < len s; i++)
		a[i] = k(s[i:i+1]);
	return a;
}

cat(a, b: array of ref Key): array of ref Key
{
	c := array[len a + len b] of ref Key;
	c[0:] = a;
	c[len a:] = b;
	return c;
}

bottom(p1: ref Key, p2: ref Key): array of ref Key
{
	return array[] of {
		p1,
		kw("Ctrl", Kctrl, 2),
		k(","),
		kw("", ' ', 6),
		k("."),
		p2,
		ki(IcHide, Khide, 3),
	};
}

mkpages()
{
	bs := ki(IcBack, 8, 2);
	ret := ki(IcRet, '\n', 3);
	ret2 := ki(IcRet, '\n', 2);
	sh := ki(IcShift, Kshift, 3);

	pages = array[4] of array of array of ref Key;
	pages[Pabc] = array[] of {
		row("qwertyuiop"),
		cat(row("asdfghjkl"), array[] of {bs}),
		cat(cat(array[] of {sh}, row("zxcvbnm")), array[] of {ret}),
		bottom(kw("?123", K123, 3), kw("áç", Kacc, 2)),
	};
	pages[P123] = array[] of {
		row("1234567890"),
		cat(row("/-|<>;&$*"), array[] of {bs}),
		cat(cat(array[] of {kw("#+=", Ksym, 3)}, row("'\"{}=()")), array[] of {ret}),
		bottom(kw("abc", Kabc, 3), kw("áç", Kacc, 2)),
	};
	pages[Psym] = array[] of {
		row("[]!?#%^~`\\"),
		cat(row("_+@:"), array[] of {
			kw("Esc", 27, 2), kw("Tab", '\t', 2),
			kw("Home", Keyboard->Home, 2), ki(IcUp, Keyboard->Up, 2), kw("End", Keyboard->End, 2),
			bs}),
		array[] of {
			kw("?123", K123, 2), kw("PgUp", Keyboard->Pgup, 2), kw("PgDn", Keyboard->Pgdown, 2),
			k(","), kw("Del", Keyboard->Del, 2), k("."),
			ki(IcLeft, Keyboard->Left, 2), ki(IcDown, Keyboard->Down, 2), ki(IcRight, Keyboard->Right, 2),
			ret2},
		bottom(kw("abc", Kabc, 3), kw("áç", Kacc, 2)),
	};
	pages[Pacc] = array[] of {
		row("áàâãéêíóôõ"),
		cat(row("úüçñªº°±£"), array[] of {bs}),
		cat(cat(array[] of {sh}, row("«»¿¡§´¨")), array[] of {ret}),
		bottom(kw("abc", Kabc, 3), kw("?123", K123, 2)),
	};
}

# the rectangle of key c of row r, in window coordinates
keyrect(r, c: int): Rect
{
	img := win.image.r;
	keys := pages[page][r];
	x := 0;
	for(i := 0; i < c; i++)
		x += keys[i].w;
	W := img.dx();
	x0 := img.min.x + x * W / Halves;
	x1 := img.min.x + (x + keys[c].w) * W / Halves;
	y0 := img.min.y + r * RowH * u;
	return Rect((x0, y0), (x1, y0 + RowH * u));
}

hit(p: Point): ref Key
{
	if(win.image == nil || !p.in(win.image.r))
		return nil;
	r := (p.y - win.image.r.min.y) / (RowH * u);
	if(r < 0 || r >= Rows)
		return nil;
	keys := pages[page][r];
	for(c := 0; c < len keys; c++)
		if(p.in(keyrect(r, c)))
			return keys[c];
	return nil;
}

# -- drawing ----------------------------------------------------------------

redraw()
{
	img := win.image;
	if(img == nil)
		return;
	img.draw(img.r, paper, nil, (0, 0));
	# a rule over the keyboard: where the window above ends
	img.draw(Rect(img.r.min, (img.r.max.x, img.r.min.y + u)), ink, nil, (0, 0));
	for(r := 0; r < Rows; r++){
		keys := pages[page][r];
		for(c := 0; c < len keys; c++)
			drawkey(img, keys[c], keyrect(r, c));
	}
	img.flush(Draw->Flushnow);
}

latched(key: ref Key): int
{
	case key.code {
	Kshift =>	return shift != 0;
	Kctrl =>	return ctrl;
	}
	return 0;
}

drawkey(img: ref Image, key: ref Key, r: Rect)
{
	r = r.inset(u);
	if(r.min.y == img.r.min.y + u)
		r.min.y += u;		# clear of the rule
	fg := ink;
	if(latched(key) || key == flashkey){
		img.draw(r, ink, nil, (0, 0));
		fg = paper;
		if(key.code == Kshift && shift == 2)	# Caps Lock: a bar under the arrow
			img.draw(Rect((r.min.x + 6*u, r.max.y - 4*u), (r.max.x - 6*u, r.max.y - 3*u)), paper, nil, (0, 0));
	}else
		img.border(r, u, ink, (0, 0));
	if(key.icon != nil){
		iconat(img, key.icon, r, fg);
		return;
	}
	s := key.label;
	f := smallf;
	if(s == nil){
		s = runestr(shifted(key.code));
		f = bigf;
	}
	if(key.code == ' '){
		# the space bar: a short bracket, no word
		cx := (r.min.x + r.max.x) / 2;
		y := r.max.y - 8*u;
		img.draw(Rect((cx - 14*u, y), (cx + 14*u, y + u)), fg, nil, (0, 0));
		img.draw(Rect((cx - 14*u, y - 3*u), (cx - 13*u, y)), fg, nil, (0, 0));
		img.draw(Rect((cx + 13*u, y - 3*u), (cx + 14*u, y)), fg, nil, (0, 0));
		return;
	}
	w := f.width(s);
	p := Point((r.min.x + r.max.x - w) / 2, (r.min.y + r.max.y - f.height) / 2);
	img.text(p, fg, (0, 0), f, s);
}

iconat(img: ref Image, ic: array of string, r: Rect, fg: ref Image)
{
	w := 0;
	for(i := 0; i < len ic; i++)
		if(len ic[i] > w)
			w = len ic[i];
	x0 := (r.min.x + r.max.x - w*u) / 2;
	y0 := (r.min.y + r.max.y - len ic * u) / 2;
	for(y := 0; y < len ic; y++){
		row := ic[y];
		# runs of ink, one draw each
		for(x := 0; x < len row; ){
			if(row[x] != '#'){
				x++;
				continue;
			}
			e := x;
			while(e < len row && row[e] == '#')
				e++;
			img.draw(Rect((x0 + x*u, y0 + y*u), (x0 + e*u, y0 + (y+1)*u)), fg, nil, (0, 0));
			x = e;
		}
	}
}

# -- input --------------------------------------------------------------------

pointer(p: ref Pointer)
{
	if(p.buttons & 1){
		if(downkey == nil){
			downkey = hit(p.xy);
			downpt = p.xy;
		}
		return;
	}
	if(downkey == nil)
		return;
	key := downkey;
	downkey = nil;
	# a key acts on release, if the finger is still on it (or nearly:
	# the GT911 reading moves a few px between down and up)
	up := hit(p.xy);
	if(up != key && abs(p.xy.x - downpt.x) + abs(p.xy.y - downpt.y) > 12*u)
		return;
	press(key);
}

press(key: ref Key)
{
	tick();
	case key.code {
	Kshift =>
		shift = (shift + 1) % 3;
		redraw();
	Kctrl =>
		ctrl = !ctrl;
		redraw();
	Kabc =>
		setpage(Pabc);
	K123 =>
		setpage(P123);
	Ksym =>
		setpage(Psym);
	Kacc =>
		setpage(Pacc);
	Khide =>
		quit();
	* =>
		c := shifted(key.code);
		if(ctrl && c < 16r80){
			if(c >= 'a' && c <= 'z')
				c -= 'a' - 1;
			else if(c >= '@' && c <= '_')
				c -= '@';
		}
		send(c);
		flash(key);
		changed := ctrl || shift == 1;
		ctrl = 0;
		if(shift == 1)
			shift = 0;
		if(changed)
			redraw();
	}
}

# Show key in reverse video now and undo it after Flashms (or when the
# next key flashes).
flash(key: ref Key)
{
	if((old := flashkey) != nil){
		flashkey = nil;
		if(old != key)
			drawone(old);
	}
	flashkey = key;
	drawone(key);
	flashgen++;
	spawn unflash(flashc, flashgen);
}

unflash(c: chan of int, g: int)
{
	sys->sleep(Flashms);
	c <-= g;
}

# redraw one key of the current page in place
drawone(key: ref Key)
{
	img := win.image;
	if(img == nil)
		return;
	keys := pages[page];
	for(r := 0; r < Rows; r++)
		for(c := 0; c < len keys[r]; c++)
			if(keys[r][c] == key){
				kr := keyrect(r, c);
				cr := kr.inset(u);
				if(cr.min.y == img.r.min.y + u)
					cr.min.y += u;
				img.draw(cr, paper, nil, (0, 0));
				drawkey(img, key, kr);
				img.flush(Draw->Flushnow);
				return;
			}
}

setpage(p: int)
{
	flashkey = nil;
	page = p;
	if(shift == 1)
		shift = 0;
	redraw();
}

send(c: int)
{
	if(sys->fprint(win.ctxt.connfd, "key %d", c) < 0)
		sys->print("keyboard: key: %r\n");
}

# the sound tick, when the device's sound is on
tick()
{
	if(ss != nil && ss->sound() == 1)
		ss->beep(2000, 15);
}

# the rune a key sends, under Shift / Caps Lock
shifted(c: int): int
{
	if(shift == 0 || (page != Pabc && page != Pacc))
		return c;
	if(c >= 'a' && c <= 'z')
		return c - 'a' + 'A';
	if(c >= 16rE0 && c <= 16rFE && c != 16rF7)	# à..þ, not ÷
		return c - 16r20;
	return c;
}

runestr(c: int): string
{
	s := "";
	s[0] = c;
	return s;
}

abs(v: int): int
{
	if(v < 0)
		return -v;
	return v;
}

# -- icons (rows of '#' ink and '.' paper, magnified by u) ------------------

IcBack := array[] of {
	"....############",
	"...#...........#",
	"..#...#.....#..#",
	".#.....#...#...#",
	"#.......#.#....#",
	"#........#.....#",
	"#.......#.#....#",
	".#.....#...#...#",
	"..#...#.....#..#",
	"...#...........#",
	"....############",
};
IcRet := array[] of {
	"............#",
	"............#",
	"....#.......#",
	"...##.......#",
	"..###########",
	".############",
	"..###........",
	"...##........",
	"....#........",
};
IcShift := array[] of {
	".....#.....",
	"....#.#....",
	"...#...#...",
	"..#.....#..",
	".#.......#.",
	"####...####",
	"...#...#...",
	"...#...#...",
	"...#...#...",
	"...#####...",
};
IcHide := array[] of {
	"#################",
	"#...............#",
	"#.##.##.##.##.#.#",
	"#...............#",
	"#.#.#######.##..#",
	"#...............#",
	"#################",
	".................",
	"......#####......",
	".......###.......",
	"........#........",
};
IcUp := array[] of {
	"....#....",
	"...###...",
	"..#####..",
	".#######.",
	"#########",
	"...###...",
	"...###...",
	"...###...",
};
IcDown := array[] of {
	"...###...",
	"...###...",
	"...###...",
	"#########",
	".#######.",
	"..#####..",
	"...###...",
	"....#....",
};
IcLeft := array[] of {
	"....#...",
	"...##...",
	"..######",
	".#######",
	"########",
	".#######",
	"..######",
	"...##...",
	"....#...",
};
IcRight := array[] of {
	"...#....",
	"...##...",
	"######..",
	"#######.",
	"########",
	"#######.",
	"######..",
	"...##...",
	"...#....",
};
