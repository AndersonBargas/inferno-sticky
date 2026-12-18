implement Vt;

#
# vt.b — the Inferno console on the Sticky's glass.
#
# Boot reaches this module with INITMOD=/dis/vt.dis and lands on a
# terminal: a 66x17 grid of 6x13 cells in the 400x240 logical screen (the
# panel doubles every pixel), a thin ruler with the wall clock and the
# battery, a row of status icons (Wi-Fi, Bluetooth, sound, microSD,
# cftunnel), a pt-BR virtual keyboard and a scrollback ring.
#
# Roots, no font files.  The character set is a 6x13 monospaced bitmap
# EMBEDDED in this module (latin-1 subset, 124 glyphs).  There is no
# Font.open, no .font/.pack read and no font parse on the boot path: the
# glyphs are expanded once into 6x13 black/paper pixels and every row is
# composed in Limbo and written straight to /dev/draw with writepixels.
# That is the whole renderer: no layers, no bands, no compose.
#
# The shell is the real /dis/sh.dis, started interactive (`-i') with its
# stdin on a pipe and stdout/stderr on a second pipe (sys->pipe; the #|
# device is in the kernel's devtab).  The VT owns the console side, which
# the kernel's console device would normally do:
#
#   - it echoes and edits the line locally (stdin here is a pipe, not
#     /dev/cons, and a pipe has no line discipline);
#   - on Enter it writes the cooked line to the shell's stdin;
#   - it reads the output pipe and drives the text grid.
#
# fd 0/1/2 of this Prog are re-pointed to the pipes; the VT keeps its own
# copy of the console on `dbgfd' for diagnostics.  This is the same
# one-VM/kprocs model the Mesa terminal already proved on silicon.
#
# Refresh: every writepixels lands on the screen image; devdraw's flush
# marks the epd dirty and the panel kproc decides partial vs full.  All
# the ink here is L0 on L3, so text changes become mono partials; a frame
# with nchg=0 is skipped by the epd.  The VT draws only when something
# changed, and shell output is committed at most once per WinOut window
# (keys are committed immediately: they are the user's feedback).
#
# Two tones, 1 px hairline under the ruler, targets >= 32 logical px
# (6.9 mm).  UI strings and comments are English.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Font, Image, Point, Rect, Pointer: import draw;

include "sh.m";

Vt: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# Any Inferno graphical program with this init (wmstart.dis, ...).
# The module name is local; the loader matches the interface signature.
App: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# --- geometry ---------------------------------------------------------
#
# The chrome (ruler and keyboard) is designed on a 400x240 base and drawn
# U times larger: U is 1 at screen scale 2 (400x240 logical screen) and 2
# at scale 1 (800x480, the panel itself), so the keys keep their 6.9 mm.
# The text body uses the whole screen with its own cell: the embedded
# 6x13 glyphs at scale 2, a font rasterised at start at scale 1.
BW:		con 400;	# chrome base
BH:		con 240;
RulerH:		con 16;		# the ruler band: clock, battery, status icons, kbd icon
BCW:		con 6;		# embedded bitmap cell (chrome, and text at U=1)
BCH:		con 13;
TextX:		con 2;		# text margin
TextFont:	con "/fonts/lucm/latin1.9.font";	# text at scale 1
ScaleFile:	con "/data/scale";
EpdCtl:		con "/dev/epdctl";

SW, SH:		int;		# the screen
U:		int;		# chrome magnification
TCW, TCH:	int;		# text cell
BodyY:		int;		# first text row (1 px gap under the rule)
MaxCol:		int;		# columns that fit
RowsFull:	int;		# text rows without the keyboard
RowsKbd:	int;		# text rows above the keyboard
MaxRows:	con 512;	# scrollback ring, in visual rows
MaxCmd:		con 512;	# runes in the input line
MaxPart:	con 8192;	# runes in one output line (cat guard)
MaxWrap:	con 128;	# rows a single logical line may wrap to

# --- virtual keyboard (pt-BR, two layers) ------------------------------
KbX:		con 8;
KbY:		con 112;
KbCols:		con 12;
KbRows:		con 4;
KbKeyW:		con 32;		# 32 logical = 6.9 mm: the design's target
KbKeyH:		con 32;
KbW:		con 384;	# 12 * 32
KbH:		con 128;	# 4 * 32

# key codes outside printable runes
Kshift:		con -1;
Kmode:		con -2;
Kup:		con -3;
Kdown:		con -4;
Kdel:		con 8;		# same as the control rune we accept from sh
Kenter:		con 10;
Kspace:		con 32;

# hit targets
TgtNone:	con 0;
TgtRuler:	con 1;
TgtBody:	con 2;
TgtKey:		con 3;

# timing (ms)
TickMs:		con 250;	# loop granularity
WinOut:		con 400;	# min gap between output commits
WinEcho:	con 200;	# min gap between echo commits while keys keep coming
ClockTicks:	con 80;		# 80 * 250 ms = 20 s: clock poll
BattTicks:	con 240;	# 240 * 250 ms = 60 s: battery and microSD poll
StatTicks:	con 40;		# 40 * 250 ms = 10 s: Wi-Fi, sound and cftunnel poll
TapPx:		con 12;		# finger slop of a tap
SwipePx:	con 24;		# vertical swipe threshold (design §5.3)
TapMs:		con 700;	# longer than this is a long press (no action)
ScrollLines:	con 6;		# one swipe == one page of scrollback

# wall clock validity: below 2020-01-01 there is no wall time (same rule
# as the Mesa ruler)
ClockMin:	con 1577836800;

# Diagnostics on the saved console fd.  Each print is a Dis handoff
# (~0.16-0.33 s on silicon), so the delivery image keeps Trace at 0.
Trace:		con 0;

# L0 / L3 as GREY8 byte values: the pixel writer needs the raw value.
Ink:		con 0;
Paper:		con 250;

State: adt {
	display:	ref Display;
	img:		ref Image;	# the screen
	paper:		ref Image;
	dbgfd:		ref Sys->FD;	# saved #c/cons, never the shell pipe

	# text model: complete visual rows in a ring, plus the output line
	# under construction (no '\n' yet) and the local echo of the input.
	lines:		array of string;
	head:		int;
	n:		int;
	part:		string;
	echo:		string;
	scroll:		int;		# visual rows back from the tail (0 = live)
	esc:		int;		# ANSI escape state (0 = none)

	# the glyph bitmaps, expanded to black/paper bytes: the embedded
	# 6x13 set for the chrome, and the text set (TCW x TCH cells)
	glyphpx:	array of byte;
	textpx:		array of byte;
	rowbuf:		array of byte;	# one SW x TCH text row
	rulerbuf:	array of byte;	# 400x16 ruler (base)
	kbbuf:		array of byte;	# 384x128 keyboard (base)
	rulerbig:	array of byte;	# U > 1: the ruler magnified
	kbbig:		array of byte;	# U > 1: the keyboard magnified

	# keyboard
	keyboard:	int;
	layer:		int;		# 0 letters, 1 digits/symbols/accents
	shift:		int;
	kbdstate:	int;		# built variant (layer*2+shift), -1 = none

	# ruler
	clk:		string;
	batt:		string;		# "78%", "" without the gauge
	battpct:	int;		# -1 = no gauge
	charging:	int;
	wifi:		int;		# -1 no card or not joined, 1..4 signal bars
	rssi:		int;
	bt:		int;		# 0 disconnected, 1 connected
	sound:		int;		# -1 unknown, 0 muted, 1 on
	sd:		int;		# 0 no card known, 1 card up
	cf:		int;		# 0 cftunnel not running, 1 connecting, 2 connected
	tickn:		int;

	# I/O
	outch:		chan of string;	# output reader -> loop (runes)
	inch:		chan of string;	# loop -> shell writer (UTF-8)
	ptrch:		chan of ref Pointer;
	btnch:		chan of string;
	kbdch:		chan of int;	# /dev/keyboard (UART fallback)
	tickch:		chan of int;
	checkch:	chan of int;	# after reclaim: is the glass still ours?

	# devices the handoff has to give back (see releaseinput)
	ptrfd:		ref Sys->FD;	# /dev/pointer, ORDWR: wakes its own reader
	kbdfd:		ref Sys->FD;	# /dev/keyboard
	ptrdone:	chan of int;	# the pointer reader left the device
	kbddone:	chan of int;	# the keyboard reader left the device
	ptrdead:	int;		# handoff: the reader must leave after one read
	kbddead:	int;
	ptrx, ptry:	int;		# last pointer position (the wake moves from it)
	shellok:	int;
	gotprompt:	int;		# first output chunk seen (boot probe)
	shellms:	int;		# cost of pipes + sh.dis load, before sh runs

	# pointer state
	downb:		int;
	down:		Point;
	downms:		int;
	downkind:	int;
	downi:		int;
	moved:		int;

	# repaint bookkeeping
	dirty:		int;		# output not yet committed
	echopend:	int;		# echo changed, not yet drawn
	drawnrows:	int;		# current-line rows in the last body draw
	lastdraw:	int;
	dead:		int;		# handed over to wm
	waitfd:		ref Sys->FD;	# /prog/<vt>/wait while the app runs
};

#
# Entry point.  The kernel calls init(nil, nil) for the INITMOD program.
# The boot path is only: load Sys, load Draw, allocate the screen and
# build three pixel buffers.  No file is opened for the terminal text.
#
init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(sys == nil)
		return;
	draw = load Draw Draw->PATH;
	if(draw == nil)
		return;

	st := ref State;
	# The screen scale must be set before the screen is attached.
	setscale();
	st.display = Display.allocate(nil);
	if(st.display == nil)
		return;
	st.img = st.display.image;
	st.paper = st.display.rgb(Paper, Paper, Paper);

	st.glyphpx = glyphpixels();
	geometry(st);
	st.rowbuf = array[SW*TCH] of byte;
	st.rulerbuf = array[BW*RulerH] of byte;
	st.kbbuf = array[KbW*KbH] of byte;
	if(U > 1){
		st.rulerbig = array[BW*U*RulerH*U] of byte;
		st.kbbig = array[KbW*U*KbH*U] of byte;
	}

	# Keep a private handle on the console before fd 0/1/2 become pipes.
	st.dbgfd = sys->open("/dev/cons", Sys->OWRITE);

	st.lines = array[MaxRows] of string;
	st.head = 0;
	st.n = 0;
	st.part = "";
	st.echo = "";
	st.scroll = 0;
	st.esc = 0;
	st.keyboard = 0;
	st.layer = 0;
	st.shift = 0;
	st.kbdstate = -1;
	st.dirty = 0;
	st.drawnrows = 1;
	st.lastdraw = nowms();
	st.tickn = 0;
	st.shellok = 0;
	st.dead = 0;
	st.downb = 0;
	st.downkind = TgtNone;
	st.downi = 0;
	st.moved = 0;
	st.clk = nowclock();
	st.wifi = -1;
	battpoll(st);
	statpoll(st);
	sdpoll(st);

	st.outch = chan[64] of string;
	st.inch = chan[32] of string;
	st.ptrch = chan[32] of ref Pointer;
	st.btnch = chan[16] of string;
	st.kbdch = chan[16] of int;
	st.tickch = chan[1] of int;
	st.checkch = chan[1] of int;
	st.ptrdone = chan[1] of int;
	st.kbddone = chan[1] of int;
	st.gotprompt = 0;

	# Welcome rows: the shell prompt (printed by sh to stderr) appends
	# right after them.
	addtext(st, "Inferno 4e · console");
	addtext(st, "tap the text: keyboard · ↑↓: history");
	addtext(st, "wm: window manager");

	# First frame before the slow I/O: the user sees the console while
	# sh loads, and the panel's first refresh is this screen.
	drawruler(st);
	drawbody(st);
	t0 := nowms();
	startshell(st);
	st.shellms = nowms() - t0;
	drawbody(st);

	# The shell, its pipe readers and the tick keep the boot fd group.
	# The VT's input devices get a private group (the FORKFD below): both
	# /dev/pointer and /dev/keyboard are single-consumer in this kernel,
	# so the handoff has to be able to drop that whole group at the
	# device (launch) without the shell holding the fds alive.
	spawn tick(st);
	sys->pctl(Sys->FORKFD, nil);

	# Input kprocs, after the first pixel (each open is a syscall that
	# blocks; pointers queue in the kernel meanwhile).
	setupio(st);
	if(Trace)
		dbg(st, sys->sprint("init: %d linhas, shell=%d", st.n, st.shellok));
	mainloop(st);
}

#
# The event loop.  Everything the VT owns arrives here on a channel: the
# pointer, the physical buttons, the UART keyboard (fallback), the shell
# output and the 250 ms tick.
#
mainloop(st: ref State)
{
	for(;;){
		alt {
		p := <-st.ptrch =>
			ptrhandle(st, p);
		s := <-st.btnch =>
			btnhandle(st, s);
		r := <-st.kbdch =>
			runehandle(st, r);
			# A burst (a pasted line, the UART) is applied whole
			# before anything is drawn: one redraw, not one per rune.
			for(more := 1; more; ){
				alt {
				r2 := <-st.kbdch =>
					runehandle(st, r2);
				* =>
					more = 0;
				}
			}
		s := <-st.outch =>
			feed(st, s);
		<-st.tickch =>
			tickhandle(st);
		<-st.checkch =>
			checkglass(st);
		}
		# Echo: drawn at once after a pause, at most every WinEcho ms
		# while keys keep coming (the tick draws what is left).  Each
		# draw is an e-ink partial; one per rune queued them faster than
		# the panel could refresh.
		if(st.echopend && !st.dead && nowms() - st.lastdraw >= WinEcho){
			st.echopend = 0;
			redrawinput(st);
		}
		if(st.dead){
			# Handed the glass to wm: stop drawing and stop
			# consuming.  The readers block on their channel sends
			# after one more event, the shell waits on its pipe.
			# When the app ends (wm's Exit), take the glass back.
			if(st.waitfd == nil)
				for(;;)
					sys->sleep(60000);
			buf := array[128] of byte;
			sys->read(st.waitfd, buf, len buf);
			reclaim(st);
		}
	}
}

#
# -- shell over two pipes -------------------------------------------------
#
# fd 0 <- read end of the input pipe; fd 1 and fd 2 <- write end of the
# output pipe.  sh -i reads fd 0 as an interactive script, prints its
# prompt ("; ") and diagnostics on fd 2, and every command it runs
# inherits the same three fds.  The VT never uses fd 0/1/2 after this
# point: diagnostics go to dbgfd.
#
startshell(st: ref State): int
{
	pin := array[2] of ref Sys->FD;
	pout := array[2] of ref Sys->FD;

	if(sys->pipe(pin) < 0){
		addtext(st, "vt: input pipe: " + errstr());
		return 0;
	}
	if(sys->pipe(pout) < 0){
		addtext(st, "vt: output pipe: " + errstr());
		return 0;
	}
	if(sys->dup(pin[0].fd, 0) < 0 || sys->dup(pout[1].fd, 1) < 0
	   || sys->dup(pout[1].fd, 2) < 0){
		addtext(st, "vt: dup of pipes: " + errstr());
		return 0;
	}

	# Readers/writers own the VT ends; the shell owns the dup'ed 0/1/2.
	spawn outread(pout[0], st.outch);
	spawn inwrite(pin[1], st.inch);

	sh := load Sh Sh->PATH;
	if(sh == nil){
		addtext(st, "vt: cannot load " + Sh->PATH + ": " + errstr());
		return 0;
	}
	spawn shellrun(st, sh);
	st.shellok = 1;
	if(Trace)
		dbg(st, "sh: " + Sh->PATH + " -i sobre pipes (fd 0/1/2)");
	return 1;
}

# sh runs in a kproc of this Prog (the Mesa terminal model): it blocks on
# its stdin read, the VT loop keeps running.
shellrun(st: ref State, sh: Sh)
{
	{
		# argv[0] is the program name: sh consumes it before option
		# parsing (any leading '-' there sets the login flag).  `-i'
		# then forces interactive mode even though fd 0 is a pipe.
		sh->init(nil, "sh" :: "-i" :: nil);
		st.shellok = 0;
		st.outch <-= "\nvt: sh exited; type wm to leave the console\n";
	} exception e {
	"*" =>
		st.shellok = 0;
		st.outch <-= "vt: sh: " + e + "\n";
	}
}

# Output reader: bytes -> runes (UTF-8 is decoded here, so a sequence split
# across two reads does not become a replacement character), chunks to the
# loop.  A short chunk is normal: pipes return what is available.
outread(fd: ref Sys->FD, ch: chan of string)
{
	buf := array[1024] of byte;
	acc := array[2048] of byte;
	accn := 0;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		if(accn + n > len acc)
			accn = 0;	# never in practice: only a broken sequence
		for(i := 0; i < n; i++)
			acc[accn+i] = buf[i];
		accn += n;
		x := 0;
		s: string;
		while(x < accn){
			(r, l) := utf8byte(acc, x, accn);
			if(l == 0)
				break;		# incomplete sequence: wait for more
			x += l;
			if(r > 0)
				s[len s] = r;
		}
		if(x > 0){
			for(i = 0; i < accn-x; i++)
				acc[i] = acc[x+i];
			accn -= x;
		}
		if(accn >= len acc)
			accn = 0;
		if(len s > 0)
			ch <-= s;
	}
}

# Input writer: cooked lines to the shell's stdin.  A pipe write can block
# while a command is not reading stdin; that blocks this kproc only, and
# the loop's channel buffers the lines the user typed.
inwrite(fd: ref Sys->FD, ch: chan of string)
{
	for(;;){
		s := <-ch;
		b := array of byte s;
		for(off := 0; off < len b;){
			w := sys->write(fd, b[off:], len b - off);
			if(w <= 0)
				break;
			off += w;
		}
	}
}

# /dev/keyboard: the kernel console queue (the UART).  The device's own
# line discipline is bypassed (it belongs to /dev/cons); the VT applies the
# rune to its editor, which is exactly what the virtual keyboard does.
kbdread(st: ref State, fd: ref Sys->FD, ch: chan of int)
{
	buf := array[64] of byte;
	acc := array[300] of byte;
	accn := 0;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		if(st.kbddead)
			break;		# the handoff's wake rune: not for us
		for(i := 0; i < n; i++)
			acc[accn++] = buf[i];
		x := 0;
		while(x < accn){
			(r, l) := utf8byte(acc, x, accn);
			if(l == 0)
				break;
			x += l;
			if(r > 0)
				ch <-= r;
		}
		if(x > 0){
			for(i := 0; i < accn-x; i++)
				acc[i] = acc[x+i];
			accn -= x;
		}
		if(accn >= len acc)
			accn = 0;
	}
	st.kbddone <-= 1;
}

# --- input devices ------------------------------------------------------

setupio(st: ref State)
{
	pfd := sys->open("/dev/pointer", Sys->ORDWR);
	if(pfd != nil){
		st.ptrfd = pfd;
		spawn ptrread(st, pfd, st.ptrch);
	}else if(Trace)
		dbg(st, "no /dev/pointer: " + errstr());

	if(buttonspresent()){
		bfd := sys->open("/dev/buttons", Sys->OREAD);
		if(bfd != nil)
			spawn btnread(bfd, st.btnch);
	}

	kfd := sys->open("/dev/keyboard", Sys->OREAD);
	if(kfd != nil){
		st.kbdfd = kfd;
		spawn kbdread(st, kfd, st.kbdch);
	}
}

ptrread(st: ref State, fd: ref Sys->FD, ch: chan of ref Pointer)
{
	b := array[64] of byte;
	for(;;){
		n := sys->read(fd, b, len b);
		if(n <= 0)
			break;
		if(st.ptrdead)
			break;		# the handoff's wake event: not for us
		p := bytes2ptr(b, n);
		if(p != nil)
			ch <-= p;
	}
	st.ptrdone <-= 1;
}

# The kernel's pointer record: "m" + x(12) + y(12) + buttons(12) + msec(12).
bytes2ptr(b: array of byte, n: int): ref Pointer
{
	if(n < 49 || int b[0] != 'm')
		return nil;
	x := int string b[1:13];
	y := int string b[13:25];
	but := int string b[25:37];
	msec := int string b[37:49];
	return ref Pointer(but, (x, y), msec);
}

btnread(fd: ref Sys->FD, ch: chan of string)
{
	buf := array[256] of byte;
	part := "";
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		part += string buf[0:n];
		for(;;){
			i := indexof(part, '\n');
			if(i < 0)
				break;
			line := trim(part[0:i]);
			part = part[i+1:];
			if(line != "")
				ch <-= line;
		}
		if(len part > 4096)
			part = part[len part-4096:];
	}
}

buttonspresent(): int
{
	fd := sys->open("/dev/buttonsinfo", Sys->OREAD);
	if(fd == nil)
		return 0;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return 0;
	f := fields(string buf[0:n]);
	if(len f >= 2 && f[0] == "ok" && f[1] == "1")
		return 1;
	return 0;
}

# 250 ms heartbeat.  One slot: if the loop is busy the tick is dropped and
# the next one comes -- no queue of stale ticks.
tick(st: ref State)
{
	for(;;){
		sys->sleep(TickMs);
		alt {
		st.tickch <-= 1 =>
			;
		* =>
			;
		}
	}
}

# --- pointer, swipe and tap --------------------------------------------

ptrhandle(st: ref State, p: ref Pointer)
{
	if(p == nil)
		return;
	st.ptrx = p.xy.x;
	st.ptry = p.xy.y;
	b := p.buttons & 1;
	if(b && !st.downb){
		st.downb = 1;
		st.down = p.xy;
		st.downms = p.msec;
		st.moved = 0;
		(k, i) := hittarget(st, p.xy);
		st.downkind = k;
		st.downi = i;
		return;
	}
	if(b && st.downb){
		if(abs(p.xy.x - st.down.x) > TapPx*U || abs(p.xy.y - st.down.y) > TapPx*U)
			st.moved = 1;
		return;
	}
	if(!b && st.downb){
		st.downb = 0;
		release(st, p);
	}
}

release(st: ref State, p: ref Pointer)
{
	dx := p.xy.x - st.down.x;
	dy := p.xy.y - st.down.y;
	dur := p.msec - st.downms;

	# Vertical swipe on the text body: down = older, up = newer.  A swipe
	# that starts on the keyboard is not a scroll (the keys own it).
	dn := Point(st.down.x/U, st.down.y/U);	# chrome base coordinates
	onkbd := st.keyboard && dn.y >= KbY && dn.y < BH
		&& dn.x >= KbX && dn.x < KbX+KbW;
	if(abs(dy) >= SwipePx*U && abs(dy) > abs(dx) && !onkbd){
		if(dy < 0)
			scrollby(st, -ScrollLines);
		else
			scrollby(st, ScrollLines);
		return;
	}
	if(st.moved || dur > TapMs)
		return;
	case st.downkind {
	TgtKey =>
		if(Trace){
			(code, span) := kbdcell(st.layer, st.downi/KbCols, st.downi%KbCols);
			if(st.shift)
				code = shiftrune(code);
			if(span > 0 && code >= ' ')
				dbg(st, sys->sprint("tap %d,%d -> tecla '%c'", st.down.x, st.down.y, code));
			else
				dbg(st, sys->sprint("tap %d,%d -> tecla %d", st.down.x, st.down.y, code));
		}
		keypress(st, st.downi);
	TgtRuler or TgtBody =>
		if(Trace)
			dbg(st, sys->sprint("tap %d,%d -> keyboard", st.down.x, st.down.y));
		togglekbd(st);
	}
}

hittarget(st: ref State, sp: Point): (int, int)
{
	p := Point(sp.x/U, sp.y/U);	# chrome base coordinates
	if(p.y < RulerH)
		return (TgtRuler, 0);
	if(st.keyboard && p.y >= KbY && p.y < KbY+KbH
	   && p.x >= KbX && p.x < KbX+KbW){
		for(r := 0; r < KbRows; r++)
			for(c := 0; c < KbCols; c++){
				(code, span) := kbdcell(st.layer, r, c);
				if(span > 0 && keyrect(r, c, span).contains(p))
					return (TgtKey, r*KbCols + c);
			}
		return (TgtBody, 0);
	}
	return (TgtBody, 0);
}

# Physical buttons: Up/Down scroll, Power toggles the keyboard.  A long or
# repeat event is accepted for Up/Down (the driver repeats while held).
btnhandle(st: ref State, s: string)
{
	f := fields(s);
	if(len f < 2)
		return;
	gpio := atoi(f[0]);
	ev := f[1];
	case gpio {
	4 =>
		if(ev == "down")
			togglekbd(st);
	5 =>
		if(ev == "down" || ev == "repeat")
			scrollby(st, ScrollLines);
	6 =>
		if(ev == "down" || ev == "repeat")
			scrollby(st, -ScrollLines);
	}
}

# --- terminal state machine --------------------------------------------

# One chunk of shell output (already decoded to runes).  The parser is
# deliberately small: newline, CR (ignored), BS, TAB, and ANSI escapes are
# skipped so a colourised program cannot paint control garbage on the
# glass.  Everything else is appended to the line under construction.
feed(st: ref State, s: string)
{
	if(len s == 0)
		return;
	if(!st.gotprompt){
		st.gotprompt = 1;
		# One boot line: the shell's first output is "the prompt is on
		# the glass" (the VT does not draw anything before it).
		dbg(st, sys->sprint("console in %dms (pipes+sh=%dms; sh -i, 0 fonts)",
			nowms(), st.shellms));
	}
	for(i := 0; i < len s; i++){
		r := s[i];
		if(st.esc != 0){
			# 1 = after ESC, 2 = CSI (ends 0x40..0x7e),
			# 3 = OSC (ends BEL)
			if(st.esc == 1){
				if(r == '[')
					st.esc = 2;
				else if(r == ']')
					st.esc = 3;
				else
					st.esc = 0;
			}else if(st.esc == 2){
				if(r >= 16r40 && r <= 16r7e)
					st.esc = 0;
			}else if(st.esc == 3){
				if(r == 7)
					st.esc = 0;
			}
			continue;
		}
		case r {
		16r1B =>
			st.esc = 1;
		10 =>
			commitline(st);
		13 =>
			;	# a bare CR is progress-bar noise here
		8 =>
			backpart(st);
		9 =>
			# tab stops every 8 columns of the output line
			col := len st.part;
			k := 8 - (col % 8);
			for(j := 0; j < k; j++)
				partadd(st, ' ');
		* =>
			if(r >= 32)
				partadd(st, r);
		}
	}
	st.scroll = 0;
	st.dirty = 1;
}

# The line under construction becomes one or more visual rows.
commitline(st: ref State)
{
	addtext(st, st.part);
	st.part = "";
}

partadd(st: ref State, r: int)
{
	if(len st.part >= MaxPart)
		return;
	st.part[len st.part] = r;
}

backpart(st: ref State)
{
	if(len st.part > 0)
		st.part = st.part[0:len st.part-1];
}

# A rune typed on the UART keyboard: same editor as the virtual one.
runehandle(st: ref State, r: int)
{
	case r {
	10 or 13 =>
		submit(st);
	8 or 127 =>
		echoerase(st);
	* =>
		if(r >= 32)
			echoappend(st, r);
	}
}

# --- editing line and the shell handoff ---------------------------------

# Local echo: the user sees every rune immediately (the shell does not
# echo: its stdin is a pipe, not a terminal).
echoappend(st: ref State, r: int)
{
	if(len st.echo >= MaxCmd)
		return;
	st.echo[len st.echo] = r;
	st.scroll = 0;
	st.echopend = 1;
}

echoerase(st: ref State)
{
	if(len st.echo == 0)
		return;
	st.echo = st.echo[0:len st.echo-1];
	st.scroll = 0;
	st.echopend = 1;
}

# Enter: the display line is completed and the shell gets the cooked line.
# `wm` is a VT builtin: it hands the glass to another UI (the way out of
# the console on a device with no UART keyboard).
# "scale" shows the screen scale; "scale 1" / "scale 2" saves it in
# /data/scale and reboots: the screen size is fixed once /dev/draw has
# attached it, and the vt applies the file at the next start.
scalecmd(st: ref State, arg: string)
{
	cur := 2;
	if(SW > BW)
		cur = 1;
	if(arg == ""){
		addtext(st, sys->sprint("scale %d (%dx%d); scale 1|2 changes it (reboots)", cur, SW, SH));
		drawbody(st);
		return;
	}
	if(arg != "1" && arg != "2"){
		addtext(st, "scale: use 1 (800x480) or 2 (400x240)");
		drawbody(st);
		return;
	}
	fd := sys->create(ScaleFile, Sys->OWRITE, 8r666);
	if(fd == nil || sys->fprint(fd, "%s\n", arg) < 0){
		addtext(st, "scale: cannot write " + ScaleFile + ": " + errstr());
		drawbody(st);
		return;
	}
	fd = nil;
	if(int arg == cur){
		addtext(st, "scale " + arg + " saved");
		drawbody(st);
		return;
	}
	addtext(st, "scale " + arg + ": rebooting");
	drawbody(st);
	sys->sleep(2500);	# let the panel show it
	ctl := sys->open(EpdCtl, Sys->OWRITE);
	if(ctl == nil || sys->fprint(ctl, "reboot") < 0){
		addtext(st, "scale: reboot failed: " + errstr() + "; saved for the next boot");
		drawbody(st);
	}
}

submit(st: ref State)
{
	line := st.echo;
	addtext(st, st.part + line);
	st.part = "";
	st.echo = "";
	st.scroll = 0;
	drawbody(st);
	st.dirty = 0;
	st.echopend = 0;

	cmd := trim(line);
	if(cmd == "wm"){
		launch(st, cmd);
		return;
	}
	if(cmd == "scale" || (len cmd > 6 && cmd[0:6] == "scale ")){
		scalecmd(st, trim(cmd[5:]));
		return;
	}
	if(st.shellok)
		st.inch <-= line + "\n";
	else
		addtext(st, "vt: shell not running (reboot needed)");
}

# The app owns /dev/pointer and /dev/keyboard while it runs, and both are
# single-consumer devices in this kernel: devpointer admits one open at a
# time (pointeropen) and devcons holds the console's kbd qlock across the
# blocking read (consread).  A reader that is merely forgotten would
# therefore make the app's open block forever -- the wm hung exactly at
# its startinput("kbd").  Each reader leaves after one more read and the
# read is fed here: a 1 px pointer move (moves do not enter the click
# queue, so the app only sees the restored position) and one rune on
# /dev/kbdin, the console's injection port.  Limbo has no close(2): the
# fds go away with this Prog's fd group in launch(), after both readers
# are out (so pointerclose/consclose do not wait for the read they used
# to protect).
releaseinput(st: ref State)
{
	if(st.ptrfd != nil){
		st.ptrdead = 1;
		sys->fprint(st.ptrfd, "m%d %d %d", st.ptrx+1, st.ptry, st.downb);
		sys->fprint(st.ptrfd, "m%d %d %d", st.ptrx, st.ptry, st.downb);
		<-st.ptrdone;
		st.ptrfd = nil;
	}
	if(st.kbdfd != nil){
		st.kbddead = 1;
		if((fd := sys->open("/dev/kbdin", Sys->OWRITE)) != nil){
			b := array[1] of byte;
			b[0] = byte '\n';
			sys->write(fd, b, 1);
		}
		<-st.kbddone;
		st.kbdfd = nil;
	}
}

# Hand the screen to a real Inferno UI.  The VT stops drawing and stops
# consuming input; the other program keeps running in this Prog (the same
# model the Mesa terminal uses for the shell, in reverse).
launch(st: ref State, cmd: string)
{
	path := "/dis/wm/wmstart.dis";
	app := load App path;
	if(app == nil){
		addtext(st, "vt: cannot load " + path + ": " + errstr());
		drawbody(st);
		return;
	}
	addtext(st, "vt: starting " + path);
	drawbody(st);
	if(Trace)
		dbg(st, "handoff: " + path);
	releaseinput(st);
	# Drop this Prog's fd group: it is the private one made in init and it
	# still holds /dev/pointer and /dev/keyboard open.  Closing the group
	# is what runs pointerclose/consclose (a bare unreferenced fd would
	# wait for the GC), i.e. what lets the app's open succeed.  The shell
	# keeps its own (pre-fork) group with the pipes, and dbgfd keeps the
	# console open for the VT's diagnostics.
	sys->pctl(Sys->NEWFD, nil);
	# The app gets the console on 0/1/2 again (its prints go to the UART,
	# where the field can see them).
	cfd := sys->open("/dev/cons", Sys->ORDWR);
	if(cfd != nil){
		sys->dup(cfd.fd, 0);
		sys->dup(cfd.fd, 1);
		sys->dup(cfd.fd, 2);
	}
	# Watch for the app's end: the wait file of this Prog reports the
	# exit of the children spawned from now on, i.e. apprun.  The wm's
	# Exit kills its whole process group, apprun included; that is the
	# event that gives the glass back to the VT (reclaim).
	st.waitfd = sys->open("/prog/" + string sys->pctl(0, nil) + "/wait", Sys->OREAD);
	st.dead = 1;
	spawn apprun(st, app, path);
}

apprun(st: ref State, app: App, path: string)
{
	# Its own process group, so that killgrp in the wm cannot reach the
	# VT's procs.
	sys->pctl(Sys->NEWPGRP, nil);
	{
		app->init(nil, path :: nil);
	} exception e {
	"*" =>
		# It failed after we parked: there is no UI and no console.
		# Say it on the UART; the glass keeps the last frame.
		dbg(st, "handoff failed: " + path + ": " + e);
	}
}

# The app the VT launched has ended: take the input devices back and
# redraw the whole console.  The keyboard opens at once; /dev/pointer
# admits one open and the app's reader may still hold it for a moment
# while the kernel tears its procs down, so a helper keeps trying.
reclaim(st: ref State)
{
	st.waitfd = nil;
	st.ptrdead = 0;
	st.kbddead = 0;
	st.ptrfd = nil;
	kfd := sys->open("/dev/keyboard", Sys->OREAD);
	if(kfd != nil){
		st.kbdfd = kfd;
		spawn kbdread(st, kfd, st.kbdch);
	}
	spawn ptrreopen(st);
	st.dead = 0;
	st.scroll = 0;
	addtext(st, "vt: wm exited");
	# The wm's windows are still on the glass: the ruler and the body
	# (which papers over everything below the ruler, keyboard included)
	# cover the whole screen.
	st.kbdstate = -1;
	# the state may have changed while wm had the glass
	battpoll(st);
	statpoll(st);
	sdpoll(st);
	drawruler(st);
	drawbody(st);
	spawn glasswatch(st);
}

# The wm's screen is freed by the GC some time after its procs are gone,
# and freeing it paints its area with the background: the console drawn
# by reclaim can be wiped a moment later.  For a few seconds, check the
# ruler band against what the VT drew and redraw everything if it
# changed.
glasswatch(st: ref State)
{
	for(i := 0; i < 20; i++){
		sys->sleep(500);
		st.checkch <-= 1;
	}
}

checkglass(st: ref State)
{
	if(st.dead)
		return;
	want := st.rulerbuf;		# the ruler as it is on the screen
	if(U > 1)
		want = st.rulerbig;
	buf := array[len want] of byte;
	if(st.img.readpixels(Rect((0, 0), (BW*U, RulerH*U)), buf) != len buf)
		return;
	for(i := 0; i < len buf; i++)
		if(buf[i] != want[i]){
			st.kbdstate = -1;
			drawruler(st);
			drawbody(st);
			return;
		}
}

ptrreopen(st: ref State)
{
	# #m directly: the union on /dev is not always visible from here.
	for(;;){
		pfd := sys->open("#m/pointer", Sys->ORDWR);
		if(pfd != nil){
			st.ptrfd = pfd;
			ptrread(st, pfd, st.ptrch);
			return;
		}
		sys->sleep(250);
	}
}

# --- scrollback ---------------------------------------------------------

visrows(st: ref State): int
{
	if(st.keyboard)
		return RowsKbd;
	return RowsFull;
}

currows(st: ref State): int
{
	return len wrap(st, st.part + st.echo);
}

# Scroll `d' rows further back (positive) or towards the tail (negative).
scrollby(st: ref State, d: int)
{
	total := st.n + currows(st);
	max := total - visrows(st);
	if(max < 0)
		max = 0;
	n := st.scroll + d;
	if(n < 0)
		n = 0;
	if(n > max)
		n = max;
	if(n == st.scroll)
		return;
	st.scroll = n;
	drawbody(st);
	# The ruler carries the "↑N" mark: how far back from the tail we are.
	# It is a 16 px band, and the epd coalesces it with the body in the
	# same refresh window.
	drawruler(st);
}

addtext(st: ref State, s: string)
{
	rows := wrap(st, s);
	for(i := 0; i < len rows; i++)
		addrow(st, rows[i]);
}

addrow(st: ref State, s: string)
{
	if(st.n < MaxRows){
		st.lines[(st.head + st.n) % MaxRows] = s;
		st.n++;
	}else{
		st.lines[st.head] = s;
		st.head = (st.head + 1) % MaxRows;
	}
}

rowat(st: ref State, i: int): string
{
	if(i < 0 || i >= st.n)
		return "";
	return st.lines[(st.head + i) % MaxRows];
}

# Split a logical line into visual rows of 66 runes.  The cell is fixed:
# the embedded bitmap gives every glyph the same 6 px advance.
wrap(st: ref State, s: string): array of string
{
	out := array[MaxWrap] of string;
	n := 0;
	while(len s > MaxCol && n < MaxWrap-1){
		out[n++] = s[0:MaxCol];
		s = s[MaxCol:];
	}
	out[n++] = s;
	return out[0:n];
}

# --- drawing ------------------------------------------------------------
#
# Every surface is composed in a Limbo byte buffer and written with one
# writepixels.  GREY8: 0 = ink (L0), 250 = paper (L3).
#

drawruler(st: ref State)
{
	b := st.rulerbuf;
	fillbuf(b, Paper);
	# The keyboard icon doubles as the target: tapping the ruler toggles
	# the keyboard (the design requires controls not to depend on a glyph).
	putbox(b, BW, RulerH, 4, 3, 18, 12, Ink);
	putrect(b, BW, RulerH, 7, 5, 15, 6, Ink);
	putrect(b, BW, RulerH, 7, 8, 8, 9, Ink);
	putrect(b, BW, RulerH, 10, 8, 11, 9, Ink);
	putrect(b, BW, RulerH, 13, 8, 14, 9, Ink);
	x := puttext(b, BW, RulerH, 24, 1, st.glyphpx, "vt", Ink);
	if(st.scroll > 0)
		x = puttext(b, BW, RulerH, x+8, 1, st.glyphpx, "↑" + string st.scroll, Ink);
	# Right to left: clock, battery (percent and gauge, or the plug while
	# charging), Wi-Fi, Bluetooth, sound, microSD, cftunnel.
	rx := BW - 6;
	if(st.clk != nil && st.clk != ""){
		rx -= txtw(st.clk);
		puttext(b, BW, RulerH, rx, 1, st.glyphpx, st.clk, Ink);
		rx -= 8;
	}
	if(st.battpct >= 0){
		rx -= txtw(st.batt);
		puttext(b, BW, RulerH, rx, 1, st.glyphpx, st.batt, Ink);
		rx -= 3;
		if(st.charging)
			rx = puticonl(b, rx, IcPlug);
		else
			rx = puticonl(b, rx, batticon(st.battpct));
		rx -= 6;
	}
	case st.wifi {
	1 =>	rx = puticonl(b, rx, IcWifi1);
	2 =>	rx = puticonl(b, rx, IcWifi2);
	3 =>	rx = puticonl(b, rx, IcWifi3);
	4 =>	rx = puticonl(b, rx, IcWifi4);
	* =>	rx = puticonl(b, rx, IcWifiOff);
	}
	rx -= 5;
	if(st.bt)
		rx = puticonl(b, rx, IcBt);
	else
		rx = puticonl(b, rx, IcBtOff);
	rx -= 5;
	if(st.sound == 1)
		rx = puticonl(b, rx, IcSpk);
	else if(st.sound == 0)
		rx = puticonl(b, rx, IcSpkOff);
	if(st.sound >= 0)
		rx -= 5;
	if(st.sd){
		rx = puticonl(b, rx, IcSd);
		rx -= 5;
	}
	if(st.cf == 2)
		rx = puticonl(b, rx, IcCloud);
	else if(st.cf == 1)
		rx = puticonl(b, rx, IcCloudOff);
	# 1 px rule under the ruler (the design's hairline)
	putrect(b, BW, RulerH, 0, RulerH-1, BW, RulerH, Ink);
	blitbase(st, Rect((0, 0), (BW, RulerH)), b, st.rulerbig);
}

# The whole text area (and the keyboard, when up).  Called when the layout
# changed: new output, a scroll, the keyboard opening/closing, a long echo
# that wrapped.
drawbody(st: ref State)
{
	rows := visrows(st);
	cur := wrap(st, st.part + st.echo);
	total := st.n + len cur;
	max := total - rows;
	if(max < 0)
		max = 0;
	if(st.scroll > max)
		st.scroll = max;
	if(st.scroll < 0)
		st.scroll = 0;
	top := total - rows - st.scroll;
	if(top < 0)
		top = 0;

	# Paper over everything below the ruler: the 1-2 px margins the rows
	# do not cover and the keyboard area.
	st.img.draw(Rect((0, BodyY), (SW, SH)), st.paper, nil, (0, 0));
	for(i := 0; i < rows; i++)
		drawrow(st, i, top, cur);
	if(st.keyboard)
		showkbd(st);

	st.drawnrows = len cur;
	st.lastdraw = nowms();
}

# One visible row, composed in rowbuf and written in one writepixels.
drawrow(st: ref State, i, top: int, cur: array of string)
{
	b := st.rowbuf;
	fillbuf(b, Paper);
	idx := top + i;
	if(idx >= 0 && idx < st.n){
		puttextg(b, SW, TCH, TextX, 0, st.textpx, TCW, TCH, rowat(st, idx), Ink);
	}else if(idx >= st.n && idx < st.n+len cur){
		k := idx - st.n;
		if(k >= 0 && k < len cur)
			puttextg(b, SW, TCH, TextX, 0, st.textpx, TCW, TCH, cur[k], Ink);
		if(k == len cur - 1 && st.scroll == 0){
			# static cursor: a 2 px bar after the echo.  No blink: on
			# e-ink a blinking cursor is a refresh per blink.
			pos := len st.part + len st.echo;
			off := 0;
			for(j := 0; j < k; j++)
				off += len cur[j];
			col := pos - off;
			if(col < 0)
				col = 0;
			if(col > MaxCol)
				col = MaxCol;
			cx := TextX + col*TCW;
			if(cx > SW-4)
				cx = SW-4;
			putrect(b, SW, TCH, cx, 1, cx+2*U, TCH, Ink);
		}
	}
	st.img.writepixels(Rect((0, BodyY + i*TCH), (SW, BodyY + (i+1)*TCH)), b);
}

# Immediate repaint after a key.  If new output is pending the layout may
# have moved (history rows shifted): do a full body draw then.  Otherwise
# only the rows of the line under construction change, which is the small
# partial the e-ink wants.
redrawinput(st: ref State)
{
	if(st.dirty){
		drawbody(st);
		st.dirty = 0;
		return;
	}
	rows := visrows(st);
	cur := wrap(st, st.part + st.echo);
	if(len cur != st.drawnrows){
		drawbody(st);
		return;
	}
	total := st.n + len cur;
	top := total - rows - st.scroll;
	if(top < 0)
		top = 0;
	for(k := 0; k < len cur; k++){
		i := st.n + k - top;
		if(i >= 0 && i < rows)
			drawrow(st, i, top, cur);
	}
	st.lastdraw = nowms();
}

# --- virtual keyboard ---------------------------------------------------

togglekbd(st: ref State)
{
	st.keyboard = 1 - st.keyboard;
	# Opening the keyboard brings the live line back: the user is about to
	# type, so a scrollback position would hide the echo.  Closing keeps
	# the current position (which is the tail unless a swipe moved it).
	if(st.keyboard)
		st.scroll = 0;
	drawbody(st);
}

# The 384x128 keyboard band, built from pixels in kbbuf.  The variant is
# cached by (layer, shift): a key that changes a modifier rebuilds it,
# which is ~50k byte writes, and every show is one writepixels.
showkbd(st: ref State)
{
	state := st.layer*2 + st.shift;
	if(state != st.kbdstate){
		buildkbd(st);
		st.kbdstate = state;
	}
	blitbase(st, Rect((KbX, KbY), (KbX+KbW, KbY+KbH)), st.kbbuf, st.kbbig);
}

buildkbd(st: ref State)
{
	b := st.kbbuf;
	fillbuf(b, Paper);
	for(r := 0; r < KbRows; r++)
		for(c := 0; c < KbCols; c++){
			(code, span) := kbdcell(st.layer, r, c);
			if(span <= 0)
				continue;
			x0 := c*KbKeyW;
			y0 := r*KbKeyH;
			x1 := (c+span)*KbKeyW;
			y1 := (r+1)*KbKeyH;
			putbox(b, KbW, KbH, x0, y0, x1, y1, Ink);
			drawkey(st, b, x0, y0, x1, y1, code);
		}
}

drawkey(st: ref State, b: array of byte, x0, y0, x1, y1: int, code: int)
{
	cx := x0 + (x1-x0)/2;
	cy := y0 + (y1-y0)/2;
	ty := y0 + 9;		# (32 - 13) / 2
	case code {
	Kshift =>
		col := Ink;
		if(st.shift){
			putrect(b, KbW, KbH, x0+1, y0+1, x1-1, y1-1, Ink);
			col = Paper;
		}
		putline(b, KbW, KbH, cx-4, cy+2, cx, cy-4, col);
		putline(b, KbW, KbH, cx, cy-4, cx+4, cy+2, col);
		putline(b, KbW, KbH, cx, cy-4, cx, cy+7, col);
	Kmode =>
		s := "123";
		if(st.layer == 1)
			s = "abc";
		puttext(b, KbW, KbH, cx - txtw(s)/2, ty, st.glyphpx, s, Ink);
	Kdel =>
		puttext(b, KbW, KbH, cx - txtw("del")/2, ty, st.glyphpx, "del", Ink);
	Kspace =>
		puttext(b, KbW, KbH, cx - txtw("space")/2, ty, st.glyphpx, "space", Ink);
	Kenter =>
		# return arrow: down on the right, left along the foot,
		# arrowhead pointing left
		putline(b, KbW, KbH, cx+5, cy-5, cx+5, cy+4, Ink);
		putline(b, KbW, KbH, cx+5, cy+4, cx-6, cy+4, Ink);
		putline(b, KbW, KbH, cx-6, cy+4, cx-1, cy, Ink);
		putline(b, KbW, KbH, cx-6, cy+4, cx-1, cy+8, Ink);
	Kup =>
		putline(b, KbW, KbH, cx, cy+6, cx, cy-5, Ink);
		putline(b, KbW, KbH, cx-4, cy+1, cx, cy-5, Ink);
		putline(b, KbW, KbH, cx, cy-5, cx+4, cy+1, Ink);
	Kdown =>
		putline(b, KbW, KbH, cx, cy-6, cx, cy+5, Ink);
		putline(b, KbW, KbH, cx-4, cy-1, cx, cy+5, Ink);
		putline(b, KbW, KbH, cx, cy+5, cx+4, cy-1, Ink);
	* =>
		r := code;
		if(st.shift)
			r = shiftrune(r);
		s := runestr(r);
		puttext(b, KbW, KbH, cx - txtw(s)/2, ty, st.glyphpx, s, Ink);
	}
}

# Tap on a key: apply the rune as if it had been typed on the console.
keypress(st: ref State, idx: int)
{
	r := idx / KbCols;
	c := idx % KbCols;
	(code, span) := kbdcell(st.layer, r, c);
	if(span <= 0)
		return;
	case code {
	Kshift =>
		st.shift = 1 - st.shift;
		showkbdonly(st);
	Kmode =>
		st.layer = 1 - st.layer;
		showkbdonly(st);
	Kdel =>
		echoerase(st);
	Kenter =>
		submit(st);
	Kup =>
		scrollby(st, ScrollLines);
	Kdown =>
		scrollby(st, -ScrollLines);
	* =>
		if(st.shift)
			code = shiftrune(code);
		echoappend(st, code);
	}
}

# A modifier changed: only the keyboard band is repainted.
showkbdonly(st: ref State)
{
	if(!st.keyboard)
		return;
	showkbd(st);
	st.lastdraw = nowms();
}

# Layout.  Returns (code, span); span 0 = the cell is covered by a wide
# key that starts earlier in the row.
kbdcell(layer: int, r: int, c: int): (int, int)
{
	if(layer == 0){
		case r {
		0 =>
			case c {
			0 => return ('q', 1);
			1 => return ('w', 1);
			2 => return ('e', 1);
			3 => return ('r', 1);
			4 => return ('t', 1);
			5 => return ('y', 1);
			6 => return ('u', 1);
			7 => return ('i', 1);
			8 => return ('o', 1);
			9 => return ('p', 1);
			10 => return (16rE1, 1);	# á
			11 => return (16rE7, 1);	# ç
			}
		1 =>
			case c {
			0 => return ('a', 1);
			1 => return ('s', 1);
			2 => return ('d', 1);
			3 => return ('f', 1);
			4 => return ('g', 1);
			5 => return ('h', 1);
			6 => return ('j', 1);
			7 => return ('k', 1);
			8 => return ('l', 1);
			9 => return (16rE3, 1);	# ã
			10 => return (16rF5, 1);	# õ
			11 => return (16rE9, 1);	# é
			}
		2 =>
			case c {
			0 => return (Kshift, 1);
			1 => return ('z', 1);
			2 => return ('x', 1);
			3 => return ('c', 1);
			4 => return ('v', 1);
			5 => return ('b', 1);
			6 => return ('n', 1);
			7 => return ('m', 1);
			8 => return ('/', 1);
			9 => return ('-', 1);
			10 => return ('.', 1);
			11 => return (Kdel, 1);
			}
		3 =>
			case c {
			0 => return (Kmode, 2);
			2 => return (Kspace, 4);
			6 => return ('|', 1);
			7 => return ('>', 1);
			8 => return (Kenter, 2);
			10 => return (Kup, 1);
			11 => return (Kdown, 1);
			}
		}
	}else{
		# layer 1: digits, punctuation and the remaining accents
		case r {
		0 =>
			if(c >= 0 && c <= 9)
				return ('1' + c, 1);
			case c {
			10 => return ('-', 1);
			11 => return ('=', 1);
			}
		1 =>
			case c {
			0 => return ('/', 1);
			1 => return (':', 1);
			2 => return (';', 1);
			3 => return ('(', 1);
			4 => return (')', 1);
			5 => return ('@', 1);
			6 => return (16r22, 1);	# "
			7 => return (16r27, 1);	# '
			8 => return ('!', 1);
			9 => return ('?', 1);
			10 => return ('_', 1);
			11 => return ('+', 1);
			}
		2 =>
			case c {
			0 => return (Kshift, 1);
			1 => return (16rE1, 1);	# á
			2 => return (16rE9, 1);	# é
			3 => return (16rED, 1);	# í
			4 => return (16rF3, 1);	# ó
			5 => return (16rFA, 1);	# ú
			6 => return (16rE2, 1);	# â
			7 => return (16rEA, 1);	# ê
			8 => return (16rF4, 1);	# ô
			9 => return (16rE0, 1);	# à
			10 => return (16rFC, 1);	# ü
			11 => return (Kdel, 1);
			}
		3 =>
			case c {
			0 => return (Kmode, 2);
			2 => return (Kspace, 4);
			6 => return ('<', 1);
			7 => return ('~', 1);
			8 => return (Kenter, 2);
			10 => return (Kup, 1);
			11 => return (Kdown, 1);
			}
		}
	}
	return (0, 0);
}

keyrect(r, c, span: int): Rect
{
	return Rect((KbX + c*KbKeyW, KbY + r*KbKeyH),
		(KbX + (c+span)*KbKeyW, KbY + (r+1)*KbKeyH));
}

#
# -- clock, battery and status --------------------------------------------
#
# The minute is polled every 20 s (a /dev/time read is cheap); a change
# repaints only the 16 px ruler band, which the epd sends as a small mono
# partial.  The battery and the microSD are read every 60 s, Wi-Fi, sound
# and cftunnel every 10 s (see the status icons below); without the gauge
# the battery slot stays empty (honest, same rule as the Mesa ruler).
#
tickhandle(st: ref State)
{
	st.tickn++;
	if(st.dirty && nowms() - st.lastdraw >= WinOut){
		drawbody(st);
		st.dirty = 0;
	}
	if((st.tickn % ClockTicks) == 0){
		s := nowclock();
		if(s != st.clk){
			st.clk = s;
			drawruler(st);
			st.lastdraw = nowms();
		}
	}
	# The icons only repaint the ruler when what they show changed: an
	# RSSI that moves inside one bar, or a battery that loses 1% without
	# moving the gauge, costs a file read, not an e-ink refresh.
	changed := 0;
	if((st.tickn % StatTicks) == 0)
		changed |= statpoll(st);
	if((st.tickn % BattTicks) == 0){
		changed |= battpoll(st);
		changed |= sdpoll(st);
	}
	if(changed){
		drawruler(st);
		st.lastdraw = nowms();
	}
}

nowclock(): string
{
	fd := sys->open("/dev/time", Sys->OREAD);
	if(fd == nil)
		return "--:--";
	buf := array[64] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return "--:--";
	v := big 0;
	d := 0;
	for(i := 0; i < n && i < len buf; i++){
		c := int buf[i];
		if(c < '0' || c > '9')
			break;
		v = v*big 10 + big (c - '0');
		d++;
	}
	if(d == 0)
		return "--:--";
	sec := int (v / big 1000000);
	if(sec < ClockMin)
		return "--:--";
	return sys->sprint("%.2d:%.2d", (sec/3600)%24, (sec/60)%60);
}

#
# -- status icons -----------------------------------------------------------
#
# Each icon is read from the file the kernel (or the program) already
# keeps, never by probing hardware: a missing file only hides or greys
# the icon.  All of them are L0 on L3, so the ruler stays a mono partial.
#
#   battery    /dev/battery (BQ27220): percent=N, status=charging
#   Wi-Fi      /net/ether0/ifstats: link 1 and rssi N (wifi/etherwifi.c)
#   Bluetooth  no driver yet: always disconnected
#   sound      /dev/buttonsinfo: sound 0|1 (the buzzer's tick, buttons.c)
#   microSD    /dev/sd0ctl: a type other than none (the card is probed on
#              the first open of sd0data; there is no card-detect pin)
#   cftunnel   /tmp/cftunnel, written by cftunnel: its pid and how many
#              edge connections are registered; a pid gone from /prog
#              means it is not running
#
# The poll functions return 1 when what the ruler shows changed.

# Signal bars from the RSSI.  A bar only changes when the RSSI crosses
# the threshold by RssiHyst dB, so a link that hovers on -70 dBm does not
# repaint the ruler every 10 s.
RssiHyst:	con 3;

rssibars(rssi: int): int
{
	if(rssi == 0)	# no reading (a card without RSSI): call it full
		return 4;
	if(rssi >= -60)
		return 4;
	if(rssi >= -70)
		return 3;
	if(rssi >= -80)
		return 2;
	return 1;
}

readsmall(path: string): string
{
	fd := sys->open(path, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

# value of "key=" in a key=value line, nil if absent
kv(s, key: string): string
{
	k := key + "=";
	for(i := 0; i + len k <= len s; i++){
		if(s[i:i+len k] != k || (i > 0 && s[i-1] != ' ' && s[i-1] != '\n'))
			continue;
		j := i + len k;
		e := j;
		while(e < len s && s[e] != ' ' && s[e] != '\n' && s[e] != '%')
			e++;
		return s[j:e];
	}
	return nil;
}

battpoll(st: ref State): int
{
	pct := -1;
	chg := 0;
	s := readsmall("/dev/battery");
	if(s != nil){
		v := kv(s, "percent");
		if(v != nil && v != "" && v[0] >= '0' && v[0] <= '9'){
			pct = atoi(v);
			if(pct > 100)
				pct = 100;
			chg = kv(s, "status") == "charging";
		}
	}
	txt := "";
	if(pct >= 0)
		txt = string pct + "%";
	if(pct == st.battpct && chg == st.charging && txt == st.batt)
		return 0;
	st.battpct = pct;
	st.charging = chg;
	st.batt = txt;
	return 1;
}

# Wi-Fi, Bluetooth, sound and cftunnel (the cheap, faster-moving ones).
statpoll(st: ref State): int
{
	changed := 0;

	w := -1;
	rssi := 0;
	s := readsmall("/net/ether0/ifstats");
	if(s != nil){
		link := 0;
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			f := hd ln;
			if(len f < 2)
				continue;
			case f[0] {
			"link" =>	link = f[1] == "1";
			"rssi" =>	rssi = atoi(f[1]);
			}
		}
		if(link){
			w = rssibars(rssi);
			if(st.wifi > 0 && w != st.wifi && rssi != 0){
				lo := rssibars(rssi - RssiHyst);
				hi := rssibars(rssi + RssiHyst);
				if(st.wifi >= lo && st.wifi <= hi)
					w = st.wifi;
			}
		}
	}
	if(w != st.wifi){
		st.wifi = w;
		changed = 1;
	}
	st.rssi = rssi;

	# No Bluetooth stack in the kernel yet (docs/nuttx-wifi-ble.md):
	# the icon says so.
	st.bt = 0;

	snd := -1;
	s = readsmall("/dev/buttonsinfo");
	if(s != nil){
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			f := hd ln;
			for(i := 0; i + 1 < len f; i++)
				if(f[i] == "sound"){
					snd = f[i+1] != "0";
					break;
				}
		}
	}
	if(snd != st.sound){
		st.sound = snd;
		changed = 1;
	}

	cf := 0;
	s = readsmall("/tmp/cftunnel");
	if(s != nil){
		pid := -1;
		nup := 0;
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			f := hd ln;
			if(len f < 2)
				continue;
			case f[0] {
			"pid" =>	pid = atoi(f[1]);
			"up" =>	nup = atoi(f[1]);
			}
		}
		if(pid > 0 && sys->stat("/prog/" + string pid).t0 >= 0){
			cf = 1;
			if(nup > 0)
				cf = 2;
		}
	}
	if(cf != st.cf){
		st.cf = cf;
		changed = 1;
	}
	return changed;
}

sdpoll(st: ref State): int
{
	sd := 0;
	s := readsmall("/dev/sd0ctl");
	if(s != nil){
		t := kv(s, "type");
		sd = t != nil && t != "" && t != "none";
	}
	if(sd == st.sd)
		return 0;
	st.sd = sd;
	return 1;
}

# The lines of s, each split in fields.
fieldlines(s: string): list of array of string
{
	l: list of array of string;
	i := 0;
	while(i < len s){
		j := i;
		while(j < len s && s[j] != '\n')
			j++;
		l = fields(s[i:j]) :: l;
		i = j + 1;
	}
	return l;
}

# Icons: rows of '#' (ink) and '.' (paper), at most 13 rows; drawn
# centred on the text line of the ruler.
IcWifiOff := array[] of {
	"...#######...",
	".##.......##.",
	"#....#.#....#",
	".#....#....#.",
	"..#..#.#..#..",
	"...#.....#...",
	"....#...#....",
	".....#.#.....",
	"......#......",
};
IcWifi1 := array[] of {
	"...#######...",
	".##.......##.",
	"#...........#",
	".#.........#.",
	"..#.......#..",
	"...#.....#...",
	"....#####....",
	".....###.....",
	"......#......",
};
IcWifi2 := array[] of {
	"...#######...",
	".##.......##.",
	"#...........#",
	".#.........#.",
	"..#########..",
	"...#######...",
	"....#####....",
	".....###.....",
	"......#......",
};
IcWifi3 := array[] of {
	"...#######...",
	".##.......##.",
	"#############",
	".###########.",
	"..#########..",
	"...#######...",
	"....#####....",
	".....###.....",
	"......#......",
};
IcWifi4 := array[] of {
	"...#######...",
	".###########.",
	"#############",
	".###########.",
	"..#########..",
	"...#######...",
	"....#####....",
	".....###.....",
	"......#......",
};
IcBt := array[] of {
	"...#..",
	"...##.",
	".#.#.#",
	"..###.",
	"...#..",
	"..###.",
	".#.#.#",
	"...##.",
	"...#..",
};
IcBtOff := array[] of {
	"...#......",
	"...##.....",
	".#.#.#....",
	"..###.....",
	"...#......",
	"..###.....",
	".#.#.#.#.#",
	"...##...#.",
	"...#...#.#",
};
IcPlug := array[] of {
	"..#...#..",
	"..#...#..",
	"#########",
	".#######.",
	".#######.",
	"..#####..",
	"...###...",
	"....#....",
	"....#....",
};
IcSpk := array[] of {
	"....#......",
	"...##...#..",
	"..#.#.#..#.",
	"###.#..#.#.",
	"#...#..#.#.",
	"###.#..#.#.",
	"..#.#.#..#.",
	"...##...#..",
	"....#......",
};
IcSpkOff := array[] of {
	"....#......",
	"...##......",
	"..#.#......",
	"###.#.#.#..",
	"#...#..#...",
	"###.#.#.#..",
	"..#.#......",
	"...##......",
	"....#......",
};
IcSd := array[] of {
	"..######",
	".#.#.#.#",
	"#..#.#.#",
	"#......#",
	"#......#",
	"#......#",
	"#......#",
	"#......#",
	"########",
};
IcCloud := array[] of {
	".....####.....",
	"....######....",
	"..##########..",
	".############.",
	"##############",
	"##############",
	".############.",
};
IcCloudOff := array[] of {
	".....####.....",
	"....#....#....",
	"..###.....##..",
	".#..........#.",
	"#............#",
	"#............#",
	".############.",
};

# The battery gauge: 8 columns of fill, at least one while there is charge.
batticon(pct: int): array of string
{
	n := 0;
	if(pct > 0){
		n = (pct*8 + 50) / 100;
		if(n < 1)
			n = 1;
	}
	fill := "";
	for(i := 0; i < 8; i++)
		if(i < n)
			fill += "#";
		else
			fill += ".";
	mid := "#." + fill + ".###";
	return array[] of {
		"############..",
		"#..........#..",
		mid, mid, mid, mid,
		"#..........#..",
		"############..",
	};
}

# Draw icon ic with its right edge at x (exclusive) on the ruler buffer;
# returns its left edge.
puticonl(b: array of byte, x: int, ic: array of string): int
{
	w := 0;
	for(r := 0; r < len ic; r++)
		if(len ic[r] > w)
			w = len ic[r];
	x0 := x - w;
	y0 := 1 + (BCH - len ic) / 2;
	for(r = 0; r < len ic; r++){
		row := ic[r];
		for(c := 0; c < len row; c++)
			if(row[c] == '#')
				putpix(b, BW, RulerH, x0 + c, y0 + r, Ink);
	}
	return x0;
}

#
# -- pixel helpers --------------------------------------------------------
#
# Buffers are plain GREY8 rows: 400 bytes per text row, 400 per ruler row,
# 384 per keyboard row.  Every helper clips; nothing here can write past
# the end of a buffer.
#
#
# The Dis VM runs these per pixel at a few million ops a second: a whole
# body redraw (17 text rows, the ruler and the keyboard band) cost ~3 s
# with per-pixel loops, and the vt read no touch meanwhile.  Slice copies
# are one native memmove each, so the fills double a seed run and a glyph
# row is one copy of its 6 ready-made pixels.
#
fillbuf(b: array of byte, v: int)
{
	n := len b;
	if(n <= 0)
		return;
	b[0] = byte v;
	for(k := 1; k < n; k += k){
		m := k;
		if(m > n - k)
			m = n - k;
		b[k:] = b[0:m];
	}
}

putrect(b: array of byte, w, h, x0, y0, x1, y1, v: int)
{
	if(x0 < 0)
		x0 = 0;
	if(y0 < 0)
		y0 = 0;
	if(x1 > w)
		x1 = w;
	if(y1 > h)
		y1 = h;
	if(x1 <= x0 || y1 <= y0)
		return;
	fillbuf(b[y0*w+x0:y0*w+x1], v);
	for(y := y0+1; y < y1; y++)
		b[y*w+x0:] = b[y0*w+x0:y0*w+x1];
}

putpix(b: array of byte, w, h, x, y, v: int)
{
	if(x < 0 || y < 0 || x >= w || y >= h)
		return;
	b[y*w+x] = byte v;
}

# 1 px line.  Every segment drawn here is horizontal, vertical or at 45
# degrees, so a single step loop is exact.
putline(b: array of byte, w, h, x0, y0, x1, y1, v: int)
{
	dx := x1-x0;
	dy := y1-y0;
	steps := abs(dx);
	if(abs(dy) > steps)
		steps = abs(dy);
	if(steps == 0){
		putpix(b, w, h, x0, y0, v);
		return;
	}
	for(i := 0; i <= steps; i++)
		putpix(b, w, h, x0 + dx*i/steps, y0 + dy*i/steps, v);
}

# 1 px outline of a rectangle (x1, y1 exclusive).
putbox(b: array of byte, w, h, x0, y0, x1, y1, v: int)
{
	putrect(b, w, h, x0, y0, x1, y0+1, v);
	putrect(b, w, h, x0, y1-1, x1, y1, v);
	putrect(b, w, h, x0, y0, x0+1, y1, v);
	putrect(b, w, h, x1-1, y0, x1, y1, v);
}

# Draw a run of 6x13 cells.  Returns the advance in pixels.
puttext(b: array of byte, w, h, x, y: int, px: array of byte, s: string, v: int): int
{
	n := len s;
	if(n <= 0)
		return 0;
	for(i := 0; i < n; i++){
		gx := x + i*BCW;
		if(gx >= w || gx+BCW <= 0)
			continue;
		base := glyphslot(s[i])*BCH*BCW;
		if(v == Ink && gx >= 0 && gx+BCW <= w && y >= 0 && y+BCH <= h){
			# whole cell inside: px already holds Ink/Paper, copy rows
			for(r := 0; r < BCH; r++){
				src := base + r*BCW;
				b[(y+r)*w+gx:] = px[src:src+BCW];
			}
			continue;
		}
		for(r := 0; r < BCH; r++){
			yy := y + r;
			if(yy < 0 || yy >= h)
				continue;
			off := yy*w + gx;
			src := base + r*BCW;
			for(c := 0; c < BCW; c++){
				if(gx+c < 0 || gx+c >= w)
					continue;
				if(px[src+c] == byte 0)
					b[off+c] = byte v;
			}
		}
	}
	return x + n*BCW;
}

# A run of cw x ch cells from the glyph set px (the text body).
puttextg(b: array of byte, w, h, x, y: int, px: array of byte, cw, ch: int, s: string, v: int): int
{
	n := len s;
	for(i := 0; i < n; i++){
		gx := x + i*cw;
		if(gx < 0 || gx+cw > w || y < 0 || y+ch > h)
			continue;
		base := glyphslot(s[i])*ch*cw;
		for(r := 0; r < ch; r++){
			src := base + r*cw;
			b[(y+r)*w+gx:] = px[src:src+cw];
		}
	}
	return x + n*cw;
}

# Write a buffer built on the chrome base at rectangle r (base
# coordinates), magnified U times into mag.
blitbase(st: ref State, r: Rect, b: array of byte, mag: array of byte)
{
	if(U == 1){
		st.img.writepixels(r, b);
		return;
	}
	w := r.dx();
	h := r.dy();
	bw := w*U;
	for(y := 0; y < h; y++){
		o := y*U*bw;
		src := y*w;
		for(x := 0; x < w; x++){
			v := b[src+x];
			mag[o + x*U] = v;
			mag[o + x*U + 1] = v;
		}
		mag[o+bw:] = mag[o:o+bw];
	}
	st.img.writepixels(Rect(r.min.mul(U), r.max.mul(U)), mag[0:bw*h*U]);
}

# Apply /data/scale before the screen is attached.  No file, an old
# kernel without /dev/epdctl or a bad value: the kernel's default stays.
setscale()
{
	fd := sys->open(ScaleFile, Sys->OREAD);
	if(fd == nil)
		return;
	buf := array[8] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return;
	v := trim(string buf[0:n]);
	if(v != "1" && v != "2")
		return;
	ctl := sys->open(EpdCtl, Sys->OWRITE);
	if(ctl != nil)
		sys->fprint(ctl, "scale %s", v);
}

# Screen size, chrome magnification and the text cell.
geometry(st: ref State)
{
	r := st.img.r;
	SW = r.dx();
	SH = r.dy();
	U = SW / BW;
	if(U < 1)
		U = 1;
	st.textpx = st.glyphpx;
	TCW = BCW;
	TCH = BCH;
	if(U > 1){
		(px, cw, ch) := fontpixels(st, TextFont);
		if(px != nil){
			st.textpx = px;
			TCW = cw;
			TCH = ch;
		}
	}
	BodyY = (RulerH + 1) * U;
	MaxCol = (SW - 2*TextX) / TCW;
	RowsFull = (SH - BodyY) / TCH;
	RowsKbd = (KbY*U - BodyY) / TCH;
}

# The rune of each glyph slot (the inverse of glyphslot).
slotrunes(): array of int
{
	rs := array[124] of int;
	for(i := 0; i < len rs; i++)
		rs[i] = '?';
	for(r := 32; r < 127; r++)
		rs[r-32] = r;
	for(r = 16rA0; r < 16r100; r++){
		k := glyphslot(r);
		if(k >= 95)
			rs[k] = r;
	}
	rs[122] = 16r2191;
	rs[123] = 16r2193;
	return rs;
}

# Rasterise a font into the glyph-slot layout: each slot drawn on paper
# in an off-screen GREY8 image and read back as Ink/Paper bytes.  The
# cell is the font height by the widest glyph.  Arrows the font lacks
# are drawn as lines.  nil if the font does not open.
fontpixels(st: ref State, path: string): (array of byte, int, int)
{
	f := Font.open(st.display, path);
	if(f == nil)
		return (nil, 0, 0);
	rs := slotrunes();
	cw := 0;
	for(i := 0; i < len rs; i++){
		w := f.width(runestr(rs[i]));
		if(w > cw && w < 3*f.height)
			cw = w;
	}
	ch := f.height;
	if(cw <= 0 || ch <= 0)
		return (nil, 0, 0);
	n := len rs;
	img := st.display.newimage(Rect((0, 0), (cw*n, ch)), Draw->GREY8, 0, Draw->White);
	if(img == nil)
		return (nil, 0, 0);
	ink := st.display.black;
	for(i = 0; i < n; i++)
		img.text(Point(i*cw, 0), ink, Point(0, 0), f, runestr(rs[i]));
	raw := array[cw*n*ch] of byte;
	if(img.readpixels(img.r, raw) != len raw)
		return (nil, 0, 0);
	px := array[n*ch*cw] of byte;
	for(i = 0; i < n; i++)
		for(y := 0; y < ch; y++)
			for(x := 0; x < cw; x++){
				v := byte Paper;
				if(int raw[y*cw*n + i*cw + x] < 128)
					v = byte Ink;
				px[(i*ch + y)*cw + x] = v;
			}
	# arrows: a stem and a head, if the font left the cell empty
	for(k := 122; k <= 123; k++){
		empty := 1;
		for(j := 0; j < ch*cw && empty; j++)
			if(px[k*ch*cw + j] == byte Ink)
				empty = 0;
		if(!empty)
			continue;
		c := k*ch*cw;
		mx := cw/2;
		for(y := 2; y < ch-2; y++)
			px[c + y*cw + mx] = byte Ink;
		for(d := 1; d <= 3 && mx-d >= 0 && mx+d < cw; d++){
			hy := 2 + d;
			if(k == 123)
				hy = ch-3 - d;
			px[c + hy*cw + mx-d] = byte Ink;
			px[c + hy*cw + mx+d] = byte Ink;
		}
	}
	return (px, cw, ch);
}

# Width of a run in pixels (fixed cell).
txtw(s: string): int
{
	return len s * BCW;
}

# --- the embedded monospaced glyph set -----------------------------------
#
# 124 cells of 6x13, bit 0 = leftmost pixel, one int per cell row.
# 32..126 ASCII; then the Latin-1 lowercase/uppercase accents the pt-BR UI
# and file names use; then the middle dot and two arrow glyphs.  The order
# is the contract with glyphslot().
#
glyphpixels(): array of byte
{
	glyphs := array[] of {
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		0,4,4,4,4,4,4,4,0,4,0,0,0,0,
		10,10,10,0,0,0,0,0,0,0,0,0,0,0,
		10,10,31,10,31,10,10,0,0,0,0,4,14,5,
		5,14,20,20,14,4,0,0,0,0,0,18,21,10,
		8,4,2,10,21,9,0,0,0,0,2,5,5,2,
		5,25,9,22,0,0,0,0,0,12,4,2,0,0,
		0,0,0,0,0,0,0,0,8,4,4,2,2,2,
		4,4,8,0,0,0,0,2,4,4,8,8,8,4,
		4,2,0,0,0,0,0,4,21,31,14,31,21,4,
		0,0,0,0,0,0,0,4,4,31,4,4,0,0,
		0,0,0,0,0,0,0,0,0,0,0,12,4,2,
		0,0,0,0,0,0,0,31,0,0,0,0,0,0,
		0,0,0,0,0,0,0,0,0,4,14,4,0,0,
		0,16,16,8,8,4,2,2,1,1,0,0,0,0,
		4,10,17,17,17,17,17,10,4,0,0,0,0,4,
		6,5,4,4,4,4,4,31,0,0,0,0,14,17,
		17,16,8,4,2,1,31,0,0,0,0,31,16,8,
		4,14,16,16,17,14,0,0,0,0,8,8,12,10,
		10,9,31,8,8,0,0,0,0,31,1,1,13,19,
		16,16,17,14,0,0,0,0,14,17,1,1,15,17,
		17,17,14,0,0,0,0,31,16,8,8,4,4,2,
		2,2,0,0,0,0,14,17,17,17,14,17,17,17,
		14,0,0,0,0,14,17,17,17,30,16,16,17,14,
		0,0,0,0,0,0,4,14,4,0,0,4,14,4,
		0,0,0,0,0,4,14,4,0,0,12,4,2,0,
		0,0,16,8,4,2,1,2,4,8,16,0,0,0,
		0,0,0,0,31,0,0,31,0,0,0,0,0,0,
		1,2,4,8,16,8,4,2,1,0,0,0,0,14,
		17,17,16,8,4,4,0,4,0,0,0,0,14,17,
		17,25,21,21,13,1,30,0,0,0,0,4,10,17,
		17,17,31,17,17,17,0,0,0,0,15,18,18,18,
		14,18,18,18,15,0,0,0,0,14,17,1,1,1,
		1,1,17,14,0,0,0,0,15,18,18,18,18,18,
		18,18,15,0,0,0,0,31,1,1,1,15,1,1,
		1,31,0,0,0,0,31,1,1,1,15,1,1,1,
		1,0,0,0,0,14,17,1,1,1,25,17,17,14,
		0,0,0,0,17,17,17,17,31,17,17,17,17,0,
		0,0,0,14,4,4,4,4,4,4,4,14,0,0,
		0,0,28,8,8,8,8,8,8,9,6,0,0,0,
		0,17,17,9,5,3,5,9,17,17,0,0,0,0,
		1,1,1,1,1,1,1,1,31,0,0,0,0,17,
		17,27,21,21,17,17,17,17,0,0,0,0,17,19,
		19,21,21,25,25,17,17,0,0,0,0,14,17,17,
		17,17,17,17,17,14,0,0,0,0,15,17,17,17,
		15,1,1,1,1,0,0,0,0,14,17,17,17,17,
		17,17,21,14,16,0,0,0,15,17,17,17,15,5,
		9,17,17,0,0,0,0,14,17,1,1,14,16,16,
		17,14,0,0,0,0,31,4,4,4,4,4,4,4,
		4,0,0,0,0,17,17,17,17,17,17,17,17,14,
		0,0,0,0,17,17,17,17,10,10,10,4,4,0,
		0,0,0,17,17,17,17,21,21,21,27,17,0,0,
		0,0,17,17,10,10,4,10,10,17,17,0,0,0,
		0,17,17,10,10,4,4,4,4,4,0,0,0,0,
		31,16,8,8,4,2,2,1,31,0,0,0,0,14,
		2,2,2,2,2,2,2,14,0,0,0,0,1,1,
		2,2,4,8,8,16,16,0,0,0,0,14,8,8,
		8,8,8,8,8,14,0,0,0,0,4,10,17,0,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,
		0,0,0,0,31,0,0,0,12,8,16,0,0,0,
		0,0,0,0,0,0,0,0,0,0,14,16,30,17,
		17,30,0,0,0,0,1,1,1,15,17,17,17,17,
		15,0,0,0,0,0,0,0,14,17,1,1,17,14,
		0,0,0,0,16,16,16,30,17,17,17,17,30,0,
		0,0,0,0,0,0,14,17,31,1,17,14,0,0,
		0,0,12,18,2,2,15,2,2,2,2,0,0,0,
		0,0,0,0,14,17,17,17,30,16,17,14,0,0,
		1,1,1,13,19,17,17,17,17,0,0,0,0,0,
		4,0,6,4,4,4,4,14,0,0,0,0,0,8,
		0,12,8,8,8,8,9,9,6,0,0,1,1,1,
		9,5,3,5,9,17,0,0,0,0,6,4,4,4,
		4,4,4,4,14,0,0,0,0,0,0,0,11,21,
		21,21,21,17,0,0,0,0,0,0,0,13,19,17,
		17,17,17,0,0,0,0,0,0,0,14,17,17,17,
		17,14,0,0,0,0,0,0,0,15,17,17,17,15,
		1,1,1,0,0,0,0,0,30,17,17,17,30,16,
		16,16,0,0,0,0,0,13,19,1,1,1,1,0,
		0,0,0,0,0,0,14,17,6,8,17,14,0,0,
		0,0,0,2,2,15,2,2,2,18,12,0,0,0,
		0,0,0,0,17,17,17,17,25,22,0,0,0,0,
		0,0,0,17,17,17,10,10,4,0,0,0,0,0,
		0,0,17,17,21,21,21,10,0,0,0,0,0,0,
		0,17,10,4,4,10,17,0,0,0,0,0,0,0,
		17,17,17,25,22,16,17,14,0,0,0,0,0,31,
		8,4,2,1,31,0,0,0,0,24,4,4,4,3,
		4,4,4,24,0,0,0,0,4,4,4,4,4,4,
		4,4,4,0,0,0,0,3,4,4,4,24,4,4,
		4,3,0,0,0,0,18,21,9,0,0,0,0,0,
		0,0,0,0,0,12,6,0,14,16,30,17,17,30,
		0,0,0,0,6,12,0,14,16,30,17,17,30,0,
		0,0,4,10,17,0,14,16,30,17,17,30,0,0,
		0,0,20,10,0,14,16,30,17,17,30,0,0,0,
		0,0,0,0,14,17,1,1,17,14,8,14,0,0,
		12,6,0,14,17,31,1,17,14,0,0,0,4,10,
		17,0,14,17,31,1,17,14,0,0,0,0,12,6,
		0,6,4,4,4,4,14,0,0,0,0,12,6,0,
		14,17,17,17,17,14,0,0,0,4,10,17,0,14,
		17,17,17,17,14,0,0,0,0,10,5,0,14,17,
		17,17,17,14,0,0,0,0,12,6,0,17,17,17,
		17,25,22,0,0,0,0,0,10,0,17,17,17,17,
		25,22,0,0,12,6,0,14,17,17,17,31,17,17,
		17,0,0,6,12,0,14,17,17,17,31,17,17,17,
		0,0,4,10,17,14,17,17,17,31,17,17,17,0,
		0,20,10,0,14,17,17,17,31,17,17,17,0,0,
		0,0,14,17,1,1,1,1,1,17,14,8,14,12,
		6,0,31,1,1,15,1,1,1,31,0,0,4,10,
		0,31,1,1,15,1,1,1,31,0,0,12,6,0,
		14,4,4,4,4,4,4,14,0,0,12,6,0,14,
		17,17,17,17,17,17,14,0,0,4,10,17,14,17,
		17,17,17,17,17,14,0,0,20,10,0,14,17,17,
		17,17,17,17,14,0,0,12,6,0,17,17,17,17,
		17,17,17,14,0,0,0,10,0,17,17,17,17,17,
		17,17,14,0,0,0,0,0,0,0,0,12,12,0,
		0,0,0,0,0,4,14,21,4,4,4,4,4,4,
		4,0,0,0,0,4,4,4,4,4,4,21,14,4,
		0,0,
	};
	px := array[len glyphs * BCW] of byte;
	for(i := 0; i < len glyphs; i++){
		bits := glyphs[i];
		base := i*BCW;
		for(c := 0; c < BCW; c++)
			if((bits & (1 << c)) != 0)
				px[base+c] = byte Ink;
			else
				px[base+c] = byte Paper;
	}
	return px;
}

# Rune -> cell index.  Anything not in the table draws as '?' (0x3F).
glyphslot(r: int): int
{
	if(r >= 32 && r < 127)
		return r - 32;
	case r {
	16rE1 => return 95;	# á
	16rE0 => return 96;	# à
	16rE2 => return 97;	# â
	16rE3 => return 98;	# ã
	16rE7 => return 99;	# ç
	16rE9 => return 100;	# é
	16rEA => return 101;	# ê
	16rED => return 102;	# í
	16rF3 => return 103;	# ó
	16rF4 => return 104;	# ô
	16rF5 => return 105;	# õ
	16rFA => return 106;	# ú
	16rFC => return 107;	# ü
	16rC1 => return 108;	# Á
	16rC0 => return 109;	# À
	16rC2 => return 110;	# Â
	16rC3 => return 111;	# Ã
	16rC7 => return 112;	# Ç
	16rC9 => return 113;	# É
	16rCA => return 114;	# Ê
	16rCD => return 115;	# Í
	16rD3 => return 116;	# Ó
	16rD4 => return 117;	# Ô
	16rD5 => return 118;	# Õ
	16rDA => return 119;	# Ú
	16rDC => return 120;	# Ü
	16rB7 => return 121;	# ·
	16r2191 => return 122;	# ↑
	16r2193 => return 123;	# ↓
	}
	return '?' - 32;
}

#
# -- small helpers --------------------------------------------------------
#

# Case shift for the keyboard.  Latin-1 lowercase accented runes are 32
# below their uppercase forms; ÷ (0xF7) is the one non-letter in the range.
shiftrune(r: int): int
{
	if(r >= 'a' && r <= 'z')
		return r - 32;
	if(r >= 16rE0 && r <= 16rFE && r != 16rF7)
		return r - 32;
	return r;
}

# UTF-8 decoder for byte streams.  Returns (rune, bytes) or (0, 0) when
# the sequence is incomplete; (-1, 1) for an invalid byte, which the
# caller drops.
utf8byte(a: array of byte, i: int, n: int): (int, int)
{
	c := int a[i];
	if(c < 16r80)
		return (c, 1);
	need := 0;
	r := 0;
	if((c & 16rE0) == 16rC0){
		need = 2;
		r = c & 16r1F;
	}else if((c & 16rF0) == 16rE0){
		need = 3;
		r = c & 16r0F;
	}else if((c & 16rF8) == 16rF0){
		need = 4;
		r = c & 16r07;
	}else
		return (-1, 1);
	if(n-i < need)
		return (0, 0);
	for(k := 1; k < need; k++){
		b := int a[i+k];
		if((b & 16rC0) != 16r80)
			return (-1, 1);
		r = (r << 6) | (b & 16r3F);
	}
	return (r, need);
}

runestr(c: int): string
{
	s := "";
	s[len s] = c;
	return s;
}

indexof(s: string, c: int): int
{
	for(i := 0; i < len s; i++)
		if(int s[i] == c)
			return i;
	return -1;
}

trim(s: string): string
{
	i := 0;
	while(i < len s && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
		i++;
	n := len s;
	while(n > i && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r'))
		n--;
	return s[i:n];
}

fields(s: string): array of string
{
	out := array[8] of string;
	n := 0;
	i := 0;
	while(i < len s && n < len out){
		while(i < len s && (s[i] == ' ' || s[i] == '\t'))
			i++;
		if(i >= len s)
			break;
		j := i;
		while(j < len s && s[j] != ' ' && s[j] != '\t')
			j++;
		out[n++] = s[i:j];
		i = j;
	}
	return out[0:n];
}

atoi(s: string): int
{
	v := 0;
	i := 0;
	neg := 0;
	if(i < len s && s[i] == '-'){
		neg = 1;
		i++;
	}
	while(i < len s && s[i] >= '0' && s[i] <= '9'){
		v = v*10 + int (s[i] - '0');
		i++;
	}
	if(neg)
		return -v;
	return v;
}

abs(v: int): int
{
	if(v < 0)
		return -v;
	return v;
}

nowms(): int
{
	if(sys == nil)
		return 0;
	return sys->millisec();
}

errstr(): string
{
	return sys->sprint("%r");
}

dbg(st: ref State, s: string)
{
	if(st.dbgfd == nil)
		return;
	sys->fprint(st.dbgfd, "vt: %s\n", s);
}
