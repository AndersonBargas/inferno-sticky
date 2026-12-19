implement Chess;

#
# wm/chess -- chess against the Sticky.
#
# The Sticky plays with TinyPawn (module/tinypawn.m): a small
# transformer looks at the board once and picks a move, by intuition and
# without search, like a club player in a blitz game (about 1700 on
# Lichess).  One move takes a few seconds; the header says "Thinking..."
# meanwhile.
#
# Made like Virgil (docs/wm-home.md, "the house style"): one header line
# that is also the status, big targets acting on the release, ink on
# paper, pieces and marks drawn for the scale rather than taken from a
# font, and a redraw only after something changed.
#
#	+--------------------------------------------+
#	| Your move                               ×  |
#	+-----------------+--------------------------+
#	|                 | New game                 |
#	|    the board    | You play White           |
#	|  (tap a piece,  +--------------------------+
#	|   then where    | Switch sides             |
#	|   it goes)      +--------------------------+
#	|                 | Undo                     |
#	|                 +--------------------------+
#	|                 | 12. Nf3 Nc6              |
#	|                 | Sticky: 54% to win       |
#	+-----------------+--------------------------+
#
# A pawn that reaches the last rank turns the right column into Queen,
# Rook, Bishop, Knight.  The game is kept in the app's folder after every
# move, so closing the window and coming back picks it up again.
#
# The weights (david.bin, 955 KB) come with the app: wm/chess [weights]
# looks in the current directory (Virgil starts an app in its folder,
# /n/sd/apps/chess on a microSD card), the app folders, then /lib/chess.
# The game is saved beside the weights, unless they are in /lib.
#
# Credits: TinyPawn by Xavier Tardy, from pawn by Deven Joshi (MIT);
# see NOTICE beside this file.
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

include "tinypawn.m";
	tp: Tinypawn;
	Pos, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING, BLACK: import tp;

Chess: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

WEIGHTS := array[] of {"david.bin", "/n/sd/apps/chess/david.bin",
	"/data/apps/chess/david.bin", "/lib/chess/david.bin"};
SAVE := "";	# the saved game, beside the weights

t: ref Tk->Toplevel;
display: ref Display;
u := 1;			# 2 at the 1x scale (800x480)
W, H: int;
SQ: int;		# a square, in pixels
paper := "white";
ink := "black";
TITLE, SMALL: string;
Bar: con 32;		# wm's toolbar

# the game
pos: ref Pos;			# now
past: list of ref Pos;		# before each move, newest first
moves: list of int;		# the moves played, newest first
human := 0;			# the side the person plays (0 white)
sel := -1;			# the square picked
pending := -1;			# a promotion waiting for its piece (from|to<<6)
thinking := 0;
lastwin := -1;			# the Sticky's estimate after its last move, per mille
msg := "";			# an error, shown once in the header
werr := "";			# why there is no engine
drawn := 0;
boardimg: ref Image;
stipple: ref Image;

result: chan of (int, int, string);

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "chess: no window context\n");
		raise "fail:bad context";
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	tp = load Tinypawn Tinypawn->PATH;
	if(tk == nil || tkclient == nil || tp == nil){
		sys->fprint(sys->fildes(2), "chess: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	werr = tp->init();
	tkclient->init();
	sys->pctl(Sys->NEWPGRP, nil);

	(t, nil) = tkclient->toplevel(ctxt, "", "Chess", Tkclient->Plain);
	display = t.display;
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");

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
	SQ = (H - hh() - 1) / 8;
	tkcmd(". configure -width "+string W+" -height "+string H+
		" -x "+string r.min.x+" -y "+string r.min.y);
	tkcmd("pack propagate . 0");
	tkcmd("label .probe");
	paper = colour(tkcmd(".probe cget -bg"), "white");
	ink = colour(tkcmd(".probe cget -fg"), "black");
	tkcmd("destroy .probe");
	glyphs();
	stipple = display.newimage(Rect((0, 0), (2, 2)), display.image.chans, 1, Draw->White);
	stipple.draw(Rect((0, 0), (1, 1)), display.black, nil, (0, 0));
	boardimg = display.newimage(Rect((0, 0), (8*SQ, 8*SQ)), display.image.chans, 0, Draw->White);

	argv = tl argv;
	if(werr == nil){
		werr = "no weights (david.bin)";
		files := WEIGHTS;
		if(argv != nil)
			files = array[] of {hd argv};
		for(i := 0; i < len files; i++)
			if(sys->stat(files[i]).t0 >= 0){
				werr = tp->loadweights(files[i]);
				SAVE = savefile(files[i]);
				break;
			}
	}
	restore();

	result = chan of (int, int, string);
	maybethink();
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
	(m, win, e) := <-result =>
		thinking = 0;
		if(e != nil)
			msg = e;
		else if(m >= 0){
			if(win >= 0)
				lastwin = win;
			play(m);
		}
		maybethink();
		render();
	c := <-cmd =>
		docmd(c);
	}
}

colour(s, def: string): string
{
	if(s == nil || s[0] == '!')
		return def;
	return s;
}

docmd(c: string)
{
	(nil, f) := sys->tokenize(c, " ");
	if(f == nil)
		return;
	msg = "";
	case hd f {
	"close" =>
		save();
		tkclient->wmctl(t, "exit");
		exit;
	"tap" =>
		x := int hd tl f;
		y := int hd tl tl f;
		if(x < 0 || y < 0 || x >= 8*SQ || y >= 8*SQ)
			return;
		(fl, rk) := (x/SQ, 7-y/SQ);
		if(human)
			(fl, rk) = (7-fl, 7-rk);
		tap(rk*8+fl);
	"new" =>
		if(thinking)
			return;
		newgame(human);
	"switch" =>
		if(thinking)
			return;
		human ^= 1;
		sel = -1;
		pending = -1;
		save();
	"undo" =>
		if(thinking)
			return;
		undo();
	"promo" =>
		if(pending >= 0)
			play(pending | (int hd tl f)<<12);
		pending = -1;
	* =>
		return;
	}
	maybethink();
	render();
}

newgame(side: int)
{
	pos = Pos.start();
	past = nil;
	moves = nil;
	human = side;
	sel = -1;
	pending = -1;
	lastwin = -1;
	save();
}

# a tap on a square: pick a piece of yours, then where it goes
tap(s: int)
{
	if(thinking || pos.stm != human || over() != nil)
		return;
	pending = -1;
	mv := pos.legal();
	if(sel >= 0){
		for(i := 0; i < len mv; i++)
			if(tp->mfrom(mv[i]) == sel && tp->mto(mv[i]) == s){
				if(tp->mpromo(mv[i])){
					pending = sel | s<<6;
					sel = -1;
					return;
				}
				play(mv[i]);
				return;
			}
	}
	sel = -1;
	for(i := 0; i < len mv; i++)
		if(tp->mfrom(mv[i]) == s)
			sel = s;
}

play(m: int)
{
	past = pos.copy() :: past;
	moves = m :: moves;
	pos.make(m);
	sel = -1;
	save();
}

# take back the last move of the person (and the Sticky's reply)
undo()
{
	sel = -1;
	pending = -1;
	do{
		if(past == nil)
			return;
		pos = hd past;
		past = tl past;
		moves = tl moves;
	}while(pos.stm != human);
	lastwin = -1;
	save();
}

maybethink()
{
	if(thinking || pos.stm == human || over() != nil || werr != nil)
		return;
	thinking = 1;
	spawn think(pos.copy(), hist());
}

think(p: ref Pos, h: array of int)
{
	result <-= tp->think(p, h);
}

# the 16-bit hashes of the positions since the last capture or pawn move
hist(): array of int
{
	l: list of int;
	l = (pos.hash() & 16rFFFF) :: nil;
	if(pos.half > 0)
		for(q := past; q != nil; q = tl q){
			l = ((hd q).hash() & 16rFFFF) :: l;
			if((hd q).half == 0)
				break;
		}
	a := array[len l] of int;
	for(i := 0; l != nil; l = tl l)
		a[i++] = hd l;
	return a;
}

# nil while the game goes on
over(): string
{
	if(len pos.legal() == 0){
		if(!pos.incheck())
			return "Stalemate: a draw";
		if(pos.stm == human)
			return "Checkmate: the Sticky wins";
		return "Checkmate: you win";
	}
	if(pos.half >= 100)
		return "Draw: fifty moves";
	h := pos.hash();
	n := 1;
	for(q := past; q != nil; q = tl q)
		if((hd q).hash() == h)
			n++;
	if(n >= 3)
		return "Draw: threefold repetition";
	minor := 0;
	for(s := 0; s < 64; s++)
		case pos.sq[s] & 7 {
		PAWN or ROOK or QUEEN =>
			return nil;
		KNIGHT or BISHOP =>
			minor++;
		}
	if(minor <= 1)
		return "Draw: not enough to mate";
	return nil;
}

status(): string
{
	if(msg != nil)
		return msg;
	if(werr != nil)
		return werr;
	if((s := over()) != nil)
		return s;
	if(thinking)
		return "Thinking...";
	if(pending >= 0)
		return "Promote to...";
	if(pos.stm == human){
		if(pos.incheck())
			return "Check: your move";
		return "Your move";
	}
	return "The Sticky's move";
}

#
# Saving: the side, then the moves from the start, one a line
#

save()
{
	if(SAVE == nil)
		return;
	s := "human "+"wb"[human:human+1]+"\n";
	for(l := revi(moves); l != nil; l = tl l)
		s += tp->uci(hd l)+"\n";
	fd := sys->create(SAVE, Sys->OWRITE, 8r644);
	if(fd != nil){
		b := array of byte s;
		sys->write(fd, b, len b);
	}
}

savefile(weights: string): string
{
	for(i := len weights-1; i >= 0; i--)
		if(weights[i] == '/')
			break;
	if(i < 0)
		return "game";
	dir := weights[0:i];
	if(len dir >= 4 && dir[0:4] == "/lib")
		return nil;
	return dir+"/game";
}

restore()
{
	newgame(0);
	fd := sys->open(SAVE, Sys->OREAD);
	if(fd == nil)
		return;
	b := array[8192] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return;
	(nil, l) := sys->tokenize(string b[0:n], "\n");
	for(; l != nil; l = tl l){
		ln := hd l;
		if(ln == "human b")
			human = 1;
		else if(ln != "human w"){
			m := pos.find(ln);
			if(m < 0)
				break;
			past = pos.copy() :: past;
			moves = m :: moves;
			pos.make(m);
		}
	}
}

revi(l: list of int): list of int
{
	r: list of int;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

#
# Moves in algebraic notation, for the last moves row
#

san(p: ref Pos, m: int): string
{
	fr := tp->mfrom(m);
	dst := tp->mto(m);
	pc := p.sq[fr] & 7;
	s := "";
	if(pc == KING && (dst-fr == 2 || fr-dst == 2)){
		s = "O-O";
		if(dst < fr)
			s = "O-O-O";
	}else{
		cap := p.sq[dst] != 0 || (pc == PAWN && dst == p.ep);
		if(pc == PAWN){
			if(cap)
				s[0] = 'a'+(fr&7);
		}else{
			s[0] = " PNBRQK"[pc];
			# another piece of the kind that can go there too
			(file, rank, other) := (0, 0, 0);
			mv := p.legal();
			for(i := 0; i < len mv; i++){
				f2 := tp->mfrom(mv[i]);
				if(f2 != fr && tp->mto(mv[i]) == dst && (p.sq[f2]&7) == pc){
					other = 1;
					if((f2&7) == (fr&7))
						file = 1;
					if((f2>>3) == (fr>>3))
						rank = 1;
				}
			}
			if(other){
				if(!file)
					s[len s] = 'a'+(fr&7);
				else if(!rank)
					s[len s] = '1'+(fr>>3);
				else
					s += sys->sprint("%c%c", 'a'+(fr&7), '1'+(fr>>3));
			}
		}
		if(cap)
			s += "x";
		s += sys->sprint("%c%c", 'a'+(dst&7), '1'+(dst>>3));
		if(tp->mpromo(m))
			s += "="+" PNBRQK"[tp->mpromo(m):tp->mpromo(m)+1];
	}
	q := p.copy();
	q.make(m);
	if(q.incheck()){
		if(len q.legal() == 0)
			s += "#";
		else
			s += "+";
	}
	return s;
}

# "12. Nf3 Nc6" or "12... Nc6": the last move of each side
lastmoves(): string
{
	if(moves == nil)
		return "No moves yet";
	m1 := hd moves;
	p1 := hd past;
	s1 := san(p1, m1);
	if(p1.stm == 1){	# black moved last
		if(tl moves != nil){
			p0 := hd tl past;
			return sys->sprint("%d. %s %s", p0.full, san(p0, hd tl moves), s1);
		}
		return sys->sprint("%d... %s", p1.full, s1);
	}
	return sys->sprint("%d. %s", p1.full, s1);
}

#
# Drawing
#

hh(): int
{
	return 30*u;
}

render()
{
	if(drawn)
		tkcmd("destroy .p");
	drawn = 1;
	tkcmd("frame .p -bg "+paper);

	# header: the status, and the close cross
	tkcmd("frame .p.h -height "+string hh()+" -bg "+paper);
	tkcmd("pack propagate .p.h 0");
	tkcmd("label .p.h.close -image gclose -width "+string (48*u)+" -bg "+paper);
	tkcmd("bind .p.h.close <ButtonRelease-1> {send cmd close}");
	vline(".p.h.s0");
	tkcmd("pack .p.h.close .p.h.s0 -side right -fill y");
	tkcmd("label .p.h.t -font "+TITLE+" -anchor w -bg "+paper+" -fg "+ink+
		" -text "+tk->quote(status()));
	tkcmd("pack .p.h.t -side left -fill both -expand 1 -padx "+string (8*u));
	tkcmd("pack .p.h -side top -fill x");
	hline(".p.hs");
	tkcmd("pack .p.hs -side top -fill x");

	# the board, and the column of rows beside it
	tkcmd("frame .p.b -bg "+paper);
	drawboard();
	tkcmd("panel .p.b.p -width "+string (8*SQ)+" -height "+string (8*SQ)+" -bg "+paper);
	tk->putimage(t, ".p.b.p", boardimg, nil);
	tkcmd("bind .p.b.p <ButtonRelease-1> {send cmd tap %x %y}");
	vline(".p.b.s");
	tkcmd("frame .p.b.c -bg "+paper);
	tkcmd("pack .p.b.p -side left -anchor n");
	tkcmd("pack .p.b.s -side left -fill y");
	tkcmd("pack .p.b.c -side left -fill both -expand 1");

	rows: list of (string, string, string, int);
	if(pending >= 0)
		rows = ("Queen", nil, "promo 5", 1) :: ("Rook", nil, "promo 4", 0) ::
			("Bishop", nil, "promo 3", 0) :: ("Knight", nil, "promo 2", 0) :: nil;
	else{
		side := "White";
		if(human)
			side = "Black";
		info := "";
		if(lastwin >= 0)
			info = sys->sprint("Sticky: %d%% to win", (lastwin+5)/10);
		undo := "Take back your last move";
		if(moves == nil)
			undo = "Nothing to take back";
		rows = ("New game", "You play "+side, "new", 0) ::
			("Switch sides", "The Sticky takes your side", "switch", 0) ::
			("Undo", undo, "undo", 0) ::
			(lastmoves(), info, nil, 0) :: nil;
	}
	n := len rows;
	rh := (8*SQ - (n-1)) / n;
	for(i := 0; rows != nil; rows = tl rows){
		(title, sub, c, inv) := hd rows;
		w := ".p.b.c.r"+string i;
		row(w, title, sub, c, inv, rh);
		tkcmd("pack "+w+" -side top -fill x");
		if(tl rows != nil){
			hline(w+"s");
			tkcmd("pack "+w+"s -side top -fill x");
		}
		i++;
	}
	tkcmd("pack .p.b -side top -fill both -expand 1");
	tkcmd("pack .p -fill both -expand 1");
	tkcmd("update");
}

# one row: the title over the small line; the whole row is the target
row(w, title, sub, c: string, inv, height: int)
{
	(bg, fg) := (paper, ink);
	if(inv)
		(bg, fg) = (ink, paper);
	tkcmd("frame "+w+" -height "+string height+" -bg "+bg);
	tkcmd("pack propagate "+w+" 0");
	tkcmd("label "+w+".t -font "+TITLE+" -anchor sw -bg "+bg+" -fg "+fg+" -text "+tk->quote(title));
	ws := w :: (w+".t") :: nil;
	if(sub != nil){
		tkcmd("label "+w+".s -font "+SMALL+" -anchor nw -bg "+bg+" -fg "+fg+" -text "+tk->quote(sub));
		tkcmd("pack "+w+".t "+w+".s -side top -fill both -expand 1 -padx "+string (10*u));
		ws = (w+".s") :: ws;
	}else{
		tkcmd(w+".t configure -anchor w");
		tkcmd("pack "+w+".t -side top -fill both -expand 1 -padx "+string (10*u));
	}
	if(c != nil)
		for(; ws != nil; ws = tl ws)
			tkcmd("bind "+hd ws+" <ButtonRelease-1> {send cmd "+c+"}");
}

sqrect(s: int): Rect
{
	(fl, rk) := (s&7, s>>3);
	if(human)
		(fl, rk) = (7-fl, 7-rk);
	return Rect((fl*SQ, (7-rk)*SQ), ((fl+1)*SQ, (8-rk)*SQ));
}

drawboard()
{
	img := boardimg;
	img.draw(img.r, display.white, nil, (0, 0));
	for(s := 0; s < 64; s++)
		if(((s>>3) + (s&7)) % 2 == 0)	# a1 is dark
			img.draw(sqrect(s), stipple, nil, (0, 0));
	# the last move: a thin frame on both squares
	if(moves != nil){
		m := hd moves;
		frame(img, sqrect(tp->mfrom(m)), u);
		frame(img, sqrect(tp->mto(m)), u);
	}
	# the king in check
	if(pos.incheck())
		for(s = 0; s < 64; s++)
			if(pos.sq[s] == (KING | (pos.stm*BLACK)))
				frame(img, sqrect(s), 2*u);
	for(s = 0; s < 64; s++)
		if(pos.sq[s])
			piece(img, sqrect(s), pos.sq[s]&7, pos.sq[s]&BLACK);
	# the piece picked, and where it can go
	if(sel >= 0){
		frame(img, sqrect(sel), 2*u);
		mv := pos.legal();
		for(i := 0; i < len mv; i++)
			if(tp->mfrom(mv[i]) == sel)
				target(img, sqrect(tp->mto(mv[i])), pos.sq[tp->mto(mv[i])] != 0);
	}
	if(pending >= 0){
		frame(img, sqrect(pending&63), 2*u);
		frame(img, sqrect((pending>>6)&63), 2*u);
	}
	# the board's edge
	img.border(img.r, 1, display.black, (0, 0));
}

# a frame of width w inside the square, black with a white line inside it
frame(img: ref Image, r: Rect, w: int)
{
	img.border(r, w, display.black, (0, 0));
	img.border(r.inset(w), 1, display.white, (0, 0));
}

# where the picked piece can go: a dot, or corners on a capture
target(img: ref Image, r: Rect, cap: int)
{
	c := Point((r.min.x+r.max.x)/2, (r.min.y+r.max.y)/2);
	if(!cap){
		img.fillellipse(c, SQ/7+1, SQ/7+1, display.white, (0, 0));
		img.fillellipse(c, SQ/7, SQ/7, display.black, (0, 0));
		return;
	}
	k := SQ/3;
	for(i := 0; i < 4; i++){
		x := r.min.x;
		y := r.min.y;
		dx := k;
		dy := k;
		if(i & 1){
			x = r.max.x-1;
			dx = -k;
		}
		if(i & 2){
			y = r.max.y-1;
			dy = -k;
		}
		tri := array[] of {Point(x, y), Point(x+dx, y), Point(x, y+dy)};
		img.fillpoly(tri, ~0, display.black, (0, 0));
	}
}

#
# The pieces, drawn as polygons on a 64x64 grid and scaled to the square,
# so they are crisp at both scales: a white piece is paper with an ink
# outline, a black one solid ink with paper details.
#

BASE := array[] of {16,52, 48,52, 48,58, 16,58};

piece(img: ref Image, r: Rect, ty, black: int)
{
	polys: list of array of int;
	dots: list of (int, int, int);		# x, y, radius
	lines: list of array of int;		# details, in the other colour
	case ty {
	PAWN =>
		polys = array[] of {22,52, 27,34, 37,34, 42,52} :: nil;
		dots = (32, 24, 9) :: nil;
	ROOK =>
		polys = array[] of {22,52, 24,26, 40,26, 42,52} ::
			array[] of {18,12, 24,12, 24,18, 29,18, 29,12, 35,12, 35,18, 40,18, 40,12, 46,12, 46,26, 18,26} :: nil;
		lines = array[] of {22,26, 42,26} :: nil;
	BISHOP =>
		polys = array[] of {22,52, 25,40, 20,30, 32,13, 44,30, 39,40, 42,52} :: nil;
		dots = (32, 10, 4) :: nil;
		lines = array[] of {36,22, 29,32} :: array[] of {25,40, 39,40} :: nil;
	KNIGHT =>
		polys = array[] of {20,52, 25,38, 19,36, 14,30, 26,18, 28,9, 34,14, 42,16, 49,28, 48,52} :: nil;
		lines = array[] of {29,22, 31,22} :: nil;
	QUEEN =>
		polys = array[] of {18,52, 13,21, 22,36, 23,16, 29,34, 32,14, 35,34, 41,16, 42,36, 51,21, 46,52} :: nil;
		dots = (13, 19, 4) :: (23, 14, 4) :: (32, 11, 4) :: (41, 14, 4) :: (51, 19, 4) :: nil;
		lines = array[] of {19,44, 45,44} :: nil;
	KING =>
		polys = array[] of {20,52, 15,30, 26,27, 32,33, 38,27, 49,30, 44,52} ::
			array[] of {29,5, 35,5, 35,10, 40,10, 40,16, 35,16, 35,26, 29,26, 29,16, 24,16, 24,10, 29,10} :: nil;
		lines = array[] of {19,44, 45,44} :: nil;
	}
	polys = BASE :: polys;
	(fill, edge) := (display.white, display.black);
	if(black)
		(fill, edge) = (display.black, display.white);
	lw := u-1;
	for(l := polys; l != nil; l = tl l){
		pts := scale(r, hd l);
		img.fillpoly(pts, ~0, fill, (0, 0));
		img.poly(pts, Draw->Endsquare, Draw->Endsquare, lw, display.black, (0, 0));
	}
	for(d := dots; d != nil; d = tl d){
		(x, y, rad) := hd d;
		c := scale(r, array[] of {x, y})[0];
		rr := rad*SQ/64;
		img.fillellipse(c, rr, rr, fill, (0, 0));
		img.ellipse(c, rr, rr, lw, display.black, (0, 0));
	}
	for(; lines != nil; lines = tl lines){
		pts := scale(r, hd lines);
		img.line(pts[0], pts[1], Draw->Endsquare, Draw->Endsquare, lw, edge, (0, 0));
	}
}

scale(r: Rect, a: array of int): array of Point
{
	p := array[len a/2] of Point;
	for(i := 0; i < len p; i++)
		p[i] = Point(r.min.x + (a[2*i]*SQ+32)/64, r.min.y + (a[2*i+1]*SQ+32)/64);
	return p;
}

# the close cross, drawn for the scale as Virgil does
glyphs()
{
	s := 16*u;
	r := Rect((0, 0), (s, s));
	m := display.newimage(r, Draw->GREY1, 0, Draw->Black);
	i := display.newimage(r, Draw->GREY1, 0, Draw->Black);
	if(m == nil || i == nil)
		return;
	q := s/4;
	m.line((q, q), (s-q, s-q), Draw->Endsquare, Draw->Endsquare, u, display.white, (0, 0));
	m.line((s-q, q), (q, s-q), Draw->Endsquare, Draw->Endsquare, u, display.white, (0, 0));
	tkcmd("image create bitmap gclose");
	tk->putimage(t, "gclose", i, m);
}

hline(w: string)
{
	tkcmd("frame "+w+" -height 1 -bg "+ink);
}

vline(w: string)
{
	tkcmd("frame "+w+" -width 1 -bg "+ink);
}

tkcmd(s: string): string
{
	r := tk->cmd(t, s);
	if(r != nil && r[0] == '!')
		sys->fprint(sys->fildes(2), "chess: tk error on %q: %s\n", s, r);
	return r;
}
