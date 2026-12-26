implement Wm;
include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Screen, Display, Image, Rect, Point, Wmcontext, Pointer, Font: import draw;
include "wmsrv.m";
	wmsrv: Wmsrv;
	Window, Client: import wmsrv;
include "tk.m";
include "wmclient.m";
	wmclient: Wmclient;
include "string.m";
	str: String;
include "sh.m";
include "winplace.m";
	winplace: Winplace;
include "theme.m";
	theme: Theme;
include "wallpaper.m";

Wm: module {
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

argv2s(l: list of string): string
{
	if(l == nil)
		return "nil";
	return hd l;
}

Ptrstarted, Kbdstarted, Controlstarted, Controller, Fixedorigin, Docked: con 1<<iota;
Bdwidth: con 3;
Sminx, Sminy, Smaxx, Smaxy: con iota;
Minx, Miny, Maxx, Maxy: con 1<<iota;
Background: con int 16r777777FF;	# the desktop without a theme
background := Background;

screen: ref Screen;
display: ref Display;

# The desktop's picture (module/wallpaper.m).  The screen's fill is an
# image as big as the screen, so a new picture is drawn into it in place:
# what a window uncovers from then on shows it.  Decoding takes seconds,
# so it runs in a process of its own and hands the image to the loop.
wallc: chan of (ref Image, string, string);	# image, path, error
wallpath := "";
wallpid := -1;		# the decode under way, in a group of its own

ptrfocus: ref Client;
kbdfocus: ref Client;
controller: ref Client;
allowcontrol := 1;

# A barra fixa do Sticky ocupa os 32 px de baixo (ux-design §3.2/§5.1):
# a janela maximizada e' 400x208, nao cobre a toolbar.  Sem isto o max
# esconderia a barra e nao haveria como voltar.
Bar: con 32;

# The on-screen keyboard (wm/keyboard) docks at the bottom with "dock h":
# it covers the bar and the h px above it, maximised windows shrink to
# what is left above it, taps on it never take the keyboard focus from
# the window being typed into, and it stays on top of the other windows.
# "dock 0", or the client leaving, gives the space back.  When the last
# window that takes text closes, the wm tells the keyboard to exit.
dockc: ref Client;
wmwin: ref Wmclient->Window;
dockh := 0;

# Windows that made room for the keyboard without being maximised: where
# they were, to go back there when it leaves (see makeroom).
Fit: adt {
	id:	int;
	tag:	string;
	old, new:	Rect;
};
fits: list of ref Fit;

# Estado de maximizacao por (cliente, tag).  Fica aqui, e nao no Client
# do wmsrv, para nao mudar o modulo (o .dis do wmsrv e' compartilhado) e
# para o retangulo salvo sobreviver a raise/reshape.
Maxstate: adt {
	id:	int;
	tag:	string;
	r:	Rect;
};
maxstates: list of ref Maxstate;

# Ponteiro que chega antes do "start ptr" do cliente.  O wmclient mapeia a
# janela (onscreen) ANTES de pedir a entrada (startinput), entao um toque
# no X de uma titlebar recem-desenhada caia no vazio: a janela ja' estava
# no vidro, mas o cliente ainda nao tinha dito que queria o ponteiro.
# Guarda os eventos (limitado) e os entrega quando o "start ptr" chega.
# Fica no wm.b para nao mexer no Client do wmsrv (modulo compartilhado).
Ptrpend: adt {
	id:	int;
	ev:	list of ref Pointer;	# mais antigo por ultimo
};
ptrpend: list of ref Ptrpend;
Pendmax: con 16;
fakekbd: chan of string;
fakekbdin: chan of string;

# The start menu's "kill" (rio's Delete): the toolbar sends "kill", and
# the next tap on a window ends the program that owns it.  A tap on the
# desktop or on the bar gives up.  The program is found by the pid its
# tkclient/wmclient reported ("pid n", sent as the window is made); the
# wm writes killgrp to it, so a program stuck in a loop goes too, its
# window with it.  Without a pid the client is asked to "exit".
Clientpid: adt {
	id:	int;
	pid:	int;
};
clientpids: list of ref Clientpid;
killarmed := 0;		# the next tap kills
killeating := 0;	# the killing tap's press is down: swallow it till release
buttons := 0;
touchdown := 0;

ptrpendput(id: int, p: ref Pointer)
{
	for(l := ptrpend; l != nil; l = tl l){
		pp := hd l;
		if(pp.id == id){
			if(len pp.ev < Pendmax)
				pp.ev = p :: pp.ev;
			return;
		}
	}
	ptrpend = ref Ptrpend(id, p :: nil) :: ptrpend;
}

# Entrega ao cliente o que ele perdeu, na ordem em que aconteceu, e tira
# a fila dele.  O childminder do wmsrv drena o canal, entao a entrega nao
# bloqueia o laco do wm.
ptrpendflush(c: ref Client)
{
	nl: list of ref Ptrpend;
	n := 0;
	for(l := ptrpend; l != nil; l = tl l){
		pp := hd l;
		if(pp.id != c.id){
			nl = pp :: nl;
			continue;
		}
		rev: list of ref Pointer;
		for(e := pp.ev; e != nil; e = tl e)
			rev = (hd e) :: rev;
		for(e = rev; e != nil; e = tl e){
			c.ptr <-= hd e;
			n++;
		}
	}
	ptrpend = nl;
	if(n > 0)
		sys->print("wm: %d pointer event(s) held for client %d\n", n, c.id);
}

ptrpenddrop(id: int)
{
	nl: list of ref Ptrpend;
	for(l := ptrpend; l != nil; l = tl l)
		if((hd l).id != id)
			nl = (hd l) :: nl;
	ptrpend = nl;
}
# O touch do GT911 chega como ponteiro: so' loga down/up (sem desenhar
# marca nenhuma -- a marcacao 7x7 era instrumentacao da rodada do touch).
Touchdrag: con 1;
badmodule(p: string)
{
	sys->fprint(sys->fildes(2), "wm: cannot load %s: %r\n", p);
	raise "fail:bad module";
}

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys  = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	if(draw == nil)
		badmodule(Draw->PATH);

	str = load String String->PATH;
	if(str == nil)
		badmodule(String->PATH);

	wmsrv = load Wmsrv Wmsrv->PATH;
	if(wmsrv == nil)
		badmodule(Wmsrv->PATH);

	wmclient = load Wmclient Wmclient->PATH;
	if(wmclient == nil)
		badmodule(Wmclient->PATH);
	wmclient->init();

	winplace = load Winplace Winplace->PATH;
	if(winplace == nil)
		badmodule(Winplace->PATH);
	winplace->init();

	if((theme = load Theme Theme->PATH) != nil){
		theme->init();
		background = theme->current().desktop;
	}

	sys->pctl(Sys->NEWPGRP|Sys->FORKNS, nil);
	if (ctxt == nil)
		ctxt = wmclient->makedrawcontext();
	sys->print("wm: ctxt ok\n");
	display = ctxt.display;

	buts := Wmclient->Appl;
	if(ctxt.wm == nil)
		buts = Wmclient->Plain;
	win := wmclient->window(ctxt, "Wm", buts);
	wmwin = win;
	sys->print("wm: window ok\n");
	wmclient->win.reshape(((0, 0), (100, 100)));
	wmclient->win.onscreen("place");
	if(win.image == nil){
		sys->fprint(sys->fildes(2), "wm: cannot get image to draw on\n");
		raise "fail:no image";
	}
	wmclient->win.startinput("kbd" :: "ptr" :: nil);
	sys->print("wm: window and input ok\n");

	wmctxt := win.ctxt;
	sys->print("wm: before makescreen\n");
	screen = makescreen(win.image);
	sys->print("wm: makescreen ok\n");

	sys->print("wm: before wmsrv init\n");
	(clientwm, join, req) := wmsrv->init();
	sys->print("wm: wmsrv init ok\n");
	clientctxt := ref Draw->Context(ctxt.display, nil, clientwm);

	sys->print("wm: before file2chan\n");
	wmrectIO := sys->file2chan("/chan", "wmrect");
	if(wmrectIO == nil) sys->print("wm: file2chan nil\n"); else sys->print("wm: file2chan ok\n");
	if(wmrectIO == nil)
		fatal(sys->sprint("cannot make /chan/wmrect: %r"));

	sync := chan of string;
	if(argv != nil)	# nil when wm is the INITMOD
		argv = tl argv;
	# Sem argv nao sobe cliente nenhum no boot: o wm so' pinta o root com
	# a cor de fundo (makescreen) e fica no laco de eventos esperando
	# clientes.  Para subir cliente no boot, INITMOD com um argv, ou
	# "wmstart.dis /dis/wm/toolbar.dis" do sh.
	sys->print("wm: spawn command argv=%s\n", argv2s(argv));
	if(argv != nil){
		spawn command(clientctxt, argv, sync);
		sys->print("wm: spawned command\n");
		if((e := <-sync) != nil)
			fatal("cannot run command: " + e);
	}

	wallc = chan of (ref Image, string, string);
	# lib/wallpaper (and the sysset, attrdb and bufio it loads) is
	# loaded only while it is used: here for the saved path, then by
	# each decode, so none of it stays resident in the wm.
	if((wp := load Wallpaper Wallpaper->PATH) != nil){
		wp->init();
		path := wp->saved();
		wp = nil;
		setwallpaper(path);
	}

	fakekbd = chan of string;
	for(;;) alt {
	(img, path, err) := <-wallc =>
		if(path != wallpath)
			break;		# an older request
		wallpid = -1;
		if(err != nil){
			sys->print("wm: wallpaper %s: %s\n", path, err);
			break;
		}
		paintwall(img);
	c := <-win.ctl or
	c = <-wmctxt.ctl =>
		# XXX could implement "pleaseexit" in order that
		# applications can raise a warning message before
		# they're unceremoniously dumped.
		if(c == "exit")
			for(z := wmsrv->top(); z != nil; z = z.znext)
				z.ctl <-= "exit";

		wmclient->win.wmctl(c);
		if(win.image != screen.image)
			reshaped(win);
	c := <-wmctxt.kbd or
	c = int <-fakekbd =>
		if(kbdfocus != nil)
			kbdfocus.kbd <-= c;
	p := <-wmctxt.ptr =>
		# prova de touch: o GT911 chega aqui pelo device de ponteiro.
		# Marca o ponto na tela e loga o inicio/fim do toque.
		if(Touchdrag && (p.buttons & 1)){
			if(!touchdown)
				sys->print("wm: touch down x=%d y=%d\n", p.xy.x, p.xy.y);
			touchdown = 1;
		}else if(Touchdrag && touchdown)
			touchdown = 0;
		if(wmclient->win.pointer(*p))
			break;
		if(killeating){
			# the rest of the killing tap: nobody sees it
			if(p.buttons == 0)
				killeating = 0;
			break;
		}
		if(killarmed && p.buttons && buttons == 0){
			killarmed = 0;
			killeating = 1;
			killat(p.xy);
			controlevent("kill 0");
			break;
		}
		if(p.buttons && (ptrfocus == nil || buttons == 0)){
			c := wmsrv->find(p.xy);
			if(c != nil){
				# the start menu stays up, under the window that
				# now comes to the top, unless the bar is told
				if(controller != nil && ptrfocus == controller && c != controller)
					controlevent("tapout");
				ptrfocus = c;
				# a tap on the keyboard types into the window that
				# has the focus: no raise, no focus change
				if((c.flags & Docked) == 0){
					c.ctl <-= "raise";
					setfocus(win, c);
				}
			}
		}
		if(ptrfocus != nil && (ptrfocus.flags & Ptrstarted) != 0){
			# inside currently selected client or it had button down last time (might have come up)
			buttons = p.buttons;
			ptrfocus.ptr <-= p;
			break;
		}
		if(ptrfocus != nil){
			# janela ja' visivel, entrada ainda nao pedida: guarda
			# para o "start ptr" (ver Ptrpend)
			ptrpendput(ptrfocus.id, p);
			break;
		}
		buttons = 0;
	(c, rc) := <-join =>
		sys->print("wm: join client id=%d\n", c.id);
		rc <-= nil;
		# new client; inform it of the available screen rectangle.
		# XXX do we need to do this now we've got wmrect?
		c.ctl <-= "rect " + r2s(screen.image.r);
		if(allowcontrol){
			controller = c;
			c.flags |= Controller;
			allowcontrol = 0;
		}else
			controlevent("newclient " + string c.id);
		c.cursor = "cursor";
	(c, data, rc) := <-req =>
		# if client leaving
		if(rc == nil){
			offscreen(c);
			c.remove();
			ptrpenddrop(c.id);
			forgetclient(c);
			forgetpid(c);
			if(c.stop == nil)
				break;
			if(c == ptrfocus)
				ptrfocus = nil;
			if(c == kbdfocus)
				kbdfocus = nil;
			if(c == controller)
				controller = nil;
			if(c == dockc)
				setdock(nil, 0);
			controlevent("delclient " + string c.id);
			z := textclient();
			if(z == nil){
				# nothing left to type into: the keyboard goes too
				if(dockc != nil && (c.flags & Kbdstarted))
					dockc.ctl <-= "exit";
				for(z = wmsrv->top(); z != nil; z = z.znext)
					if(z.flags & Kbdstarted)
						break;
			}
			setfocus(win, z);
			c.stop <-= 1;
			break;
		}
		# no per-request print: the console is a synchronous UART, and a
		# gesture makes several requests (raise, reshape, task...)
		# out of memory refuses the request: the wm goes on, and the
		# client gets its answer
		err: string;
		{
			err = handlerequest(win, wmctxt, c, string data);
		} exception e {
		"out of memory*" =>
			err = e;
		}
		if(err != nil)
			sys->print("wm: handlerequest error: %s\n", err);
		n := len data;
		if(err != nil)
			n = -1;
		alt{
		rc <-= (n, err) =>;
		* =>;
		}
	(nil, nil, nil, wc) := <-wmrectIO.write =>
		if(wc == nil)
			break;
		alt{
		wc <-= (0, "cannot write") =>;
		* =>;
		}
	(off, nil, nil, rc) := <-wmrectIO.read =>
		if(rc == nil)
			break;
		d := array of byte r2s(screen.image.r);
		if(off > len d)
			off = len d;
		alt{
		rc <-= (d[off:], nil) =>;
		* =>;
		}
	}
}

handlerequest(win: ref Wmclient->Window, wmctxt: ref Wmcontext, c: ref Client, req: string): string
{
#sys->print("%d: %s\n", c.id, req);
	args := str->unquoted(req);
	if(args == nil)
		return "no request";
	n := len args;
	if(req[0] == '!' && n < 3)
		return "bad arg count";
	case hd args {
	"wallpaper" =>
		# wallpaper [path]: show it now (nil: the plain colour)
		path := "";
		if(n > 1)
			path = hd tl args;
		setwallpaper(path);
	"key" =>
		# key rune: wm/keyboard's keys, to the window with the focus
		# XXX should we restrict this capability to certain clients only?
		if(n != 2)
			return "bad arg count";
		if(fakekbdin == nil){
			fakekbdin = chan of string;
			spawn bufferproc(fakekbdin, fakekbd);
		}
		fakekbdin <-= hd tl args;
	"ptr" =>
		# ptr x y
		if(n != 3)
			return "bad arg count";
		if(ptrfocus != c)
			return "cannot move pointer";
		e := wmclient->win.wmctl(req);
		if(e == nil){
			c.ptr <-= nil;		# flush queue
			c.ptr <-= ref Pointer(buttons, (int hd tl args, int hd tl tl args), sys->millisec());
		}
	"cursor" =>
		# cursor hotx hoty dx dy data
		if(n != 6 && n != 1)
			return "bad arg count";
		c.cursor = req;
		if(ptrfocus == c || kbdfocus == c)
			return wmclient->win.wmctl(c.cursor);
	"start" =>
		if(n != 2)
			return "bad arg count";
		case hd tl args {
		"mouse" or
		"ptr" =>
			if((c.flags & Ptrstarted) == 0){
				c.flags |= Ptrstarted;
				ptrpendflush(c);
			}
		"kbd" =>
			if(c.flags & Docked)
				break;
			c.flags |= Kbdstarted;
			# XXX this means that any new window grabs the focus from the current
			# application, but usually you want this to happen... how can we distinguish
			# the two cases?
			setfocus(win, c);
		"control" =>
			if((c.flags & Controller) == 0)
				return "control not available";
			c.flags |= Controlstarted;
		* =>
			return "unknown input source";
		}
	"!max" or
	"!unmax" =>
		# !max tag reqid | !unmax tag reqid
		# Pedido com imagem (o prefixo '!' e' o que faz o cliente ler a
		# imagem nova).  "!max" alterna: maximiza se estiver restaurada,
		# restaura se ja' estiver maximizada; "!unmax" so' restaura.
		if(n < 3)
			return "bad arg count";
		what := hd args;
		args = tl args;
		return maxctl(c, hd args, what == "!max");
	"!reshape" =>
		# reshape tag reqid rect [how]
		# XXX allow "how" to specify that the origin of the window is never
		# changed - a new window will be created instead.
		if(n < 7)
			return "bad arg count";
		args = tl args;
		tag := hd args; args = tl args;
		args = tl args;		# skip reqid
		r: Rect;
		r.min.x = int hd args; args = tl args;
		r.min.y = int hd args; args = tl args;
		r.max.x = int hd args; args = tl args;
		r.max.y = int hd args; args = tl args;
		if(args != nil){
			case hd args{
			"onscreen" =>
				r = fitrect(r, maxrect());
			"place" =>
				r = fitrect(r, maxrect());
				r = newrect(r, maxrect());
			"exact" =>
				;
			* =>
				return "unkown placement method";
			}
		}
		return reshape(c, tag, r);
	"delete" =>
		# delete tag
		# Nao esquece o rect do max: o Tk manda "delete ." quando a
		# janela e' iconificada (task) e ela volta com o mesmo tag no
		# untask; o estado tem de sobreviver para o □ restaurar.  Quem
		# sai de vez e' o cliente, tratado em forgetclient().
		if(tl args == nil)
			return "tag required";
		# off the glass now: its image may wait for the collector, which
		# a busy machine puts off, and a minimized window stayed there
		if((w := c.window(hd tl args)) != nil)
			offscreenwin(w);
		c.setimage(hd tl args, nil);
		if(c.wins == nil && c == kbdfocus)
			setfocus(win, nil);
		# A area da janela removida e' repintada pelo libmemlayer com a
		# cor de fundo do root; nao ha' nada desenhado no root para
		# refazer (o About e' um cliente, nao um desenho do wm).
	"raise" =>
		c.top();
		keepdock(c);
	"pid" =>
		# pid n: the program behind this client, for "kill"
		if(n != 2)
			return "bad arg count";
		forgetpid(c);
		clientpids = ref Clientpid(c.id, int hd tl args) :: clientpids;
	"kill" =>
		# kill [0]: the next tap on a window ends its program
		# ("kill 0" gives up)
		killarmed = n == 1 || int hd tl args != 0;
		sys->print("wm: kill %d\n", killarmed);
		controlevent("kill " + string killarmed);
	"dock" =>
		# dock h: the keyboard takes the bottom h px (see dockc)
		if(n != 2)
			return "bad arg count";
		h := int hd tl args;
		if(h <= 0){
			if(c == dockc)
				setdock(nil, 0);
		}else
			setdock(c, h);
	"lower" =>
		c.bottom();
	"!move" or
	"!size" =>
		# !move tag reqid startx starty
		# !size tag reqid mindx mindy
		ismove := hd args == "!move";
		if(n < 3)
			return "bad arg count";
		args = tl args;
		tag := hd args; args = tl args;
		args = tl args;			# skip reqid
		w := c.window(tag);
		if(w == nil)
			return "no such tag";
		if(ismove){
			if(n != 5)
				return "bad arg count";
			return dragwin(wmctxt.ptr, c, w, Point(int hd args, int hd tl args).sub(w.r.min));
		}else{
			if(n != 5)
				return "bad arg count";
			sizewin(wmctxt.ptr, c, w, Point(int hd args, int hd tl args));
		}
	"fixedorigin" =>
		c.flags |= Fixedorigin;
	"rect" =>
		;
	"kbdfocus" =>
		if(n != 2)
			return "bad arg count";
		if(int hd tl args)
			setfocus(win, c);
		else if(c == kbdfocus)
			setfocus(win, nil);
	# controller specific messages:
	"request" =>		# can be used to test for control.
		if((c.flags & Controller) == 0)
			return "you are not in control";
	"ctl" =>
		# ctl id msg
		if((c.flags & Controlstarted) == 0)
			return "invalid request";
		if(n < 3)
			return "bad arg count";
		id := int hd tl args;
		for(z := wmsrv->top(); z != nil; z = z.znext)
			if(z.id == id)
				break;
		if(z == nil)
			return "no such client";
		z.ctl <-= str->quoted(tl tl args);
	"endcontrol" =>
		if(c != controller)
			return "invalid request";
		controller = nil;
		allowcontrol = 1;
		c.flags &= ~(Controlstarted | Controller);
	* =>
		if(c == controller || controller == nil || (controller.flags & Controlstarted) == 0)
			return "unknown control request";
		controller.ctl <-= "request " + string c.id + " " + req;
	}
	return nil;
}

Fix: con 1000;
# the window manager window has been reshaped;
# allocate a new screen, and move all the 
reshaped(win: ref Wmclient->Window)
{
	oldr := screen.image.r;
	newr := win.image.r;
	mx := Fix;
	if(oldr.dx() > 0)
		mx = newr.dx() * Fix / oldr.dx();
	my := Fix;
	if(oldr.dy() > 0)
		my = newr.dy() * Fix / oldr.dy();
	sys->print("wm: before makescreen\n");
	screen = makescreen(win.image);
	sys->print("wm: makescreen ok\n");
	for(z := wmsrv->top(); z != nil; z = z.znext){
		for(wl := z.wins; wl != nil; wl = tl wl){
			w := hd wl;
			w.img = nil;
			nr := w.r.subpt(oldr.min);
			nr.min.x = nr.min.x * mx / Fix;
			nr.min.y = nr.min.y * my / Fix;
			nr.max.x = nr.max.x * mx / Fix;
			nr.max.y = nr.max.y * my / Fix;
			nr = nr.addpt(newr.min);
			w.img = screen.newwindow(nr, Draw->Refbackup, Draw->Nofill);
			# XXX check for creation failure
			w.r = nr;
			# o rect salvo do max acompanha a mudanca de tela
			if((m := maxof(z, w.tag)) != nil){
				sr := m.r.subpt(oldr.min);
				sr.min.x = sr.min.x * mx / Fix;
				sr.min.y = sr.min.y * my / Fix;
				sr.max.x = sr.max.x * mx / Fix;
				sr.max.y = sr.max.y * my / Fix;
				m.r = sr.addpt(newr.min);
			}
			z.ctl <-= sys->sprint("!reshape %q -1 %s", w.tag, r2s(nr));
			z.ctl <-= "rect " + r2s(newr);
		}
	}
}

controlevent(e: string)
{
	if(controller != nil && (controller.flags & Controlstarted))
		controller.ctl <-= e;
}

dragwin(ptr: chan of ref Pointer, c: ref Client, w: ref Window, off: Point): string
{
	if(buttons == 0)
		return "too late";
	p: ref Pointer;
	scr := maxrect();
	Margin: con 10;
	do{
		p = <-ptr;
		org := p.xy.sub(off);
		if(org.y < scr.min.y)
			org.y = scr.min.y;
		else if(org.y > scr.max.y - Margin)
			org.y = scr.max.y - Margin;
		if(org.x < scr.min.x && org.x + w.r.dx() < scr.min.x + Margin)
			org.x = scr.min.x + Margin - w.r.dx();
		else if(org.x > scr.max.x - Margin)
			org.x = scr.max.x - Margin;
		w.img.origin(w.img.r.min, org);
	} while (p.buttons != 0);
	c.ptr <-= p;
	buttons = 0;
	r: Rect;
	r.min = p.xy.sub(off);
	r.max = r.min.add(w.r.size());
	if(r.eq(w.r))
		return "not moved";
	reshape(c, w.tag, r);
	return nil;
}

sizewin(ptrc: chan of ref Pointer, c: ref Client, w: ref Window, minsize: Point): string
{
	# A titlebar antiga pedia "size" no clique e o wm ficava parado
	# esperando o *proximo* botao (as vezes para sempre).  So' entra no
	# arrasto se o botao ainda estiver apertado, como o dragwin faz.
	if(buttons == 0)
		return "too late";
	borders := array[4] of ref Image;
	showborders(borders, w.r, Minx|Maxx|Miny|Maxy);
	screen.image.flush(Draw->Flushnow);
	while((ptr := <-ptrc).buttons == 0)
		;
	xy := ptr.xy;
	move, show: int;
	offset := Point(0, 0);
	r := w.r;
	show = Minx|Miny|Maxx|Maxy;
	if(xy.in(w.r) == 0){
		r = (xy, xy);
		move = Maxx|Maxy;
	}else {
		if(xy.x < (r.min.x+r.max.x)/2){
			move=Minx;
			offset.x = xy.x - r.min.x;
		}else{
			move=Maxx;
			offset.x = xy.x - r.max.x;
		}
		if(xy.y < (r.min.y+r.max.y)/2){
			move |= Miny;
			offset.y = xy.y - r.min.y;
		}else{
			move |= Maxy;
			offset.y = xy.y - r.max.y;
		}
	}
	return reshape(c, w.tag, sweep(ptrc, r, offset, borders, move, show, minsize));
}

# Retangulo util da tela: tudo menos a barra fixa de baixo (ou o
# teclado, quando ele esta' acoplado e e' mais alto que a barra).
maxrect(): Rect
{
	r := screen.image.r;
	h := Bar;
	if(dockh > h)
		h = dockh;
	if(r.dy() > h)
		r.max.y -= h;
	return r;
}

# The keyboard docks (c, h) or leaves (nil, 0).  Every maximised window
# is asked to take the new maximum: the client reissues the reshape,
# exactly as when the screen itself changes size (reshaped).
setdock(c: ref Client, h: int)
{
	if(dockc != nil && dockc != c)
		dockc.flags &= ~Docked;
	dockc = c;
	dockh = h;
	if(c != nil){
		c.flags |= Docked;
		c.flags &= ~Kbdstarted;
		if(c == kbdfocus){
			for(z := wmsrv->top(); z != nil; z = z.znext)
				if(z != c && (z.flags & Kbdstarted))
					break;
			setfocus(wmwin, z);
		}
	}
	sys->print("wm: dock %d\n", h);
	if(c == nil)
		giveback();
	else
		makeroom(kbdfocus);
	mr := maxrect();
	for(m := maxstates; m != nil; m = tl m){
		ms := hd m;
		for(z := wmsrv->top(); z != nil; z = z.znext)
			if(z.id == ms.id && z != c){
				# the childminder drains ctl: this does not block
				if((w := z.window(ms.tag)) != nil && !w.r.eq(mr))
					z.ctl <-= sys->sprint("!reshape %q -1 %s", ms.tag, r2s(mr));
				break;
			}
	}
	if(c != nil)
		c.top();
}

# The window being typed into, when it is not maximised, moves up clear of
# the docked keyboard; what does not fit even so is cut from its height.
makeroom(c: ref Client)
{
	if(dockc == nil || c == nil || c == dockc)
		return;
	w := c.window(".");
	if(w == nil || maxof(c, w.tag) != nil || fitof(c, w.tag) != nil)
		return;
	mr := maxrect();
	if(w.r.max.y <= mr.max.y || !w.r.Xrect(screen.image.r))
		return;
	up := w.r.max.y - mr.max.y;
	if(up > w.r.min.y - mr.min.y)
		up = w.r.min.y - mr.min.y;
	r := w.r.subpt((0, up));
	r.max.y = mr.max.y;
	fits = ref Fit(c.id, w.tag, w.r, r) :: fits;
	c.ctl <-= sys->sprint("!reshape %q -1 %s", w.tag, r2s(r));
}

# The keyboard left: the windows that made room go back, unless they were
# moved since.  One minimised meanwhile goes back when it returns (reshape).
giveback()
{
	l := fits;
	fits = nil;
	for(; l != nil; l = tl l){
		f := hd l;
		for(z := wmsrv->top(); z != nil; z = z.znext)
			if(z.id == f.id)
				break;
		if(z == nil)
			continue;
		if((m := maxof(z, f.tag)) != nil){
			if(m.r.eq(f.new))
				m.r = f.old;
			continue;
		}
		w := z.window(f.tag);
		if(w == nil)
			fits = f :: fits;
		else if(w.r.eq(f.new) || w.r.eq(f.old))	# old: it has not moved yet
			z.ctl <-= sys->sprint("!reshape %q -1 %s", f.tag, r2s(f.old));
	}
}

fitof(c: ref Client, tag: string): ref Fit
{
	for(l := fits; l != nil; l = tl l)
		if((hd l).id == c.id && (hd l).tag == tag)
			return hd l;
	return nil;
}

forgetfit(c: ref Client)
{
	nl: list of ref Fit;
	for(l := fits; l != nil; l = tl l)
		if((hd l).id != c.id)
			nl = hd l :: nl;
	fits = nl;
}

# Ask for the picture at path ("" or nil: the plain colour).
setwallpaper(path: string)
{
	wallpath = path;
	# One decode at a time: a newer pick stops the one under way (and
	# its inflate) instead of running beside it, each holding its own
	# picture -- a few taps in Virgil were a few decodes at once.
	if(wallpid >= 0){
		kill(wallpid, "killgrp");
		wallpid = -1;
	}
	if(path == nil){
		paintwall(nil);
		return;
	}
	pidc := chan of int;
	spawn wallproc(path, screen.image.r, pidc);
	wallpid = <-pidc;
}

wallproc(path: string, r: Rect, pidc: chan of int)
{
	pidc <-= sys->pctl(Sys->NEWPGRP, nil);
	img: ref Image;
	err := "cannot load "+Wallpaper->PATH;
	if((wp := load Wallpaper Wallpaper->PATH) != nil){
		wp->init();
		(img, err) = wp->read(display, path, r);
	}
	wallc <-= (img, path, err);
}

# Draw img (nil: the plain colour) into the screen's fill and repaint the
# desktop where no window covers it: a mask with a hole for every window.
paintwall(img: ref Image)
{
	fill := screen.fill;
	if(fill.r.dx() <= 1)
		return;		# a one-pixel colour: no room for a picture
	if(img == nil)
		fill.draw(fill.r, display.color(background), nil, (0, 0));
	else
		fill.draw(fill.r, img, nil, img.r.min);
	r := screen.image.r;
	mask := display.newimage(r, Draw->GREY1, 0, Draw->White);
	if(mask == nil)
		return;
	for(z := wmsrv->top(); z != nil; z = z.znext)
		for(wl := z.wins; wl != nil; wl = tl wl)
			if((hd wl).img != nil)		# r: on the screen (img.r is the client's)
				mask.draw((hd wl).r, display.black, nil, (0, 0));
	screen.image.draw(r, fill, mask, r.min);
	screen.image.flush(Draw->Flushnow);
}

# A client that leaves takes its windows off the screen at once.  Its
# images are only freed when the collector sweeps them (a Tk or wmclient
# toplevel is a cycle), which with the idle GC can be a minute away; till
# then the window stayed on top of whatever it covered -- the keyboard
# left a white band over the toolbar and over the window that had just
# grown.  An origin off the screen repaints what it uncovers and marks
# the panel dirty in the same step.
offscreen(c: ref Client)
{
	for(l := c.wins; l != nil; l = tl l)
		offscreenwin(hd l);
}

offscreenwin(w: ref Wmsrv->Window)
{
	if((i := w.img) != nil)
		i.origin(i.r.min, (screen.image.r.max.x + 16, i.r.min.y));
}

# The topmost program that reads the keyboard and has a window on the
# glass, or nil.  A minimised one does not count: the Log is always there,
# and the way back to it is the bar, under the docked keyboard.  A Tk
# window is deleted when minimised; a wmclient one goes past the corner of
# the screen (see sanitizerect).
textclient(): ref Client
{
	for(z := wmsrv->top(); z != nil; z = z.znext)
		if(z.flags & Kbdstarted)
			for(l := z.wins; l != nil; l = tl l)
				if((hd l).r.Xrect(screen.image.r))
					return z;
	return nil;
}

# Whatever comes to the front, the docked keyboard stays above it.
keepdock(c: ref Client)
{
	if(dockc != nil && c != dockc)
		dockc.top();
}

forgetpid(c: ref Client)
{
	nl: list of ref Clientpid;
	for(l := clientpids; l != nil; l = tl l)
		if((hd l).id != c.id)
			nl = hd l :: nl;
	clientpids = nl;
}

pidof(c: ref Client): int
{
	for(l := clientpids; l != nil; l = tl l)
		if((hd l).id == c.id)
			return (hd l).pid;
	return -1;
}

# The process group of pid, from /prog/pid/status ("pid pgrp user ..."),
# or -1.
pgrpof(pid: int): int
{
	fd := sys->open("/prog/" + string pid + "/status", Sys->OREAD);
	if(fd == nil)
		return -1;
	buf := array[128] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return -1;
	(nf, f) := sys->tokenize(string buf[0:n], " \t");
	if(nf < 2)
		return -1;
	return int hd tl f;
}

# A process still in the group that pid, gone, was the leader of (a group
# has its leader's number), or -1.  A program whose main process died
# leaves its helpers, a timer say, and they keep its window: nobody there
# answers "exit" any more.
memberof(pid: int): int
{
	fd := sys->open("/prog", Sys->OREAD);
	if(fd == nil)
		return -1;
	for(;;){
		(n, d) := sys->dirread(fd);
		if(n <= 0)
			return -1;
		for(i := 0; i < n; i++)
			if(pgrpof(int d[i].name) == pid)
				return int d[i].name;
	}
}

# The killing tap of "kill" landed at xy.  The bar (the controller) and
# the desktop are never killed: a tap there gives up.  Neither is a
# program that shares the wm's or the bar's process group: killgrp
# would take the window system with it.
killat(xy: Point)
{
	c := wmsrv->find(xy);
	if(c == nil || c == controller){
		sys->print("wm: kill: no window there\n");
		return;
	}
	pid := pidof(c);
	g := -1;
	if(pid > 0){
		g = pgrpof(pid);
		if(g < 0 && (pid = memberof(pid)) > 0)
			g = pgrpof(pid);
	}
	safe := g > 0 && g != pgrpof(sys->pctl(0, nil));
	if(safe && controller != nil && (cp := pidof(controller)) > 0)
		safe = g != pgrpof(cp);
	if(!safe){
		# no pid, or one we must not touch: ask the program to go
		sys->print("wm: kill client %d: exit (pid %d, pgrp %d)\n", c.id, pid, g);
		c.ctl <-= "exit";
		return;
	}
	sys->print("wm: kill client %d: killgrp %d (pid %d)\n", c.id, g, pid);
	if(kill(pid, "killgrp") < 0){
		sys->print("wm: kill pid %d: %r\n", pid);
		c.ctl <-= "exit";
		return;
	}
	# its windows leave the glass now; the client's going (its channel
	# closing) does the rest of the bookkeeping
	offscreen(c);
}

maxof(c: ref Client, tag: string): ref Maxstate
{
	for(m := maxstates; m != nil; m = tl m)
		if((hd m).id == c.id && (hd m).tag == tag)
			return hd m;
	return nil;
}

forgetmax(c: ref Client, tag: string)
{
	nl: list of ref Maxstate;
	for(m := maxstates; m != nil; m = tl m)
		if(!((hd m).id == c.id && (hd m).tag == tag))
			nl = hd m :: nl;
	maxstates = nl;
}

forgetclient(c: ref Client)
{
	nl: list of ref Maxstate;
	for(m := maxstates; m != nil; m = tl m)
		if((hd m).id != c.id)
			nl = hd m :: nl;
	maxstates = nl;
	forgetfit(c);
}

# Coloca o tag no estado maximizado, guardando o rect atual.  Usado pelo
# "!max".
maximizerect(c: ref Client, tag: string): Rect
{
	if(maxof(c, tag) == nil){
		w := c.window(tag);
		if(w != nil){
			maxstates = ref Maxstate(c.id, tag, w.r) :: maxstates;
			sys->print("wm: max id=%d tag=%q saves %s\n", c.id, tag, r2s(w.r));
		}
	}
	return maxrect();
}

unmaximizerect(c: ref Client, tag: string): Rect
{
	if((m := maxof(c, tag)) != nil){
		r := m.r;
		forgetmax(c, tag);
		sys->print("wm: unmax id=%d tag=%q restores %s\n", c.id, tag, r2s(r));
		return r;
	}
	if((w := c.window(tag)) != nil)
		return w.r;
	return maxrect();
}

# !max tag reqid | !unmax tag reqid.  "!max" alterna o estado; "!unmax"
# restaura sem alternar.  Sempre termina com uma imagem (reshape) para o
# cliente que fez o pedido nao ficar preso no recvimage.
maxctl(c: ref Client, tag: string, domax: int): string
{
	w := c.window(tag);
	if(w == nil){
		sys->print("wm: max id=%d tag=%q: no such window\n", c.id, tag);
		return "no such tag";
	}
	if(domax && maxof(c, tag) != nil){
		# ja' maximizada: o clique alterna (max -> unmax)
		return reshape(c, tag, unmaximizerect(c, tag));
	}
	if(domax)
		return reshape(c, tag, maximizerect(c, tag));
	return reshape(c, tag, unmaximizerect(c, tag));
}

# Um retangulo invalido vindo do cliente nao pode alocar uma imagem
# absurda nem travar o wm.  Canonicaliza, garante 1x1 e encaixa na tela;
# o epd ainda sanitiza o dirty rect antes do refresh.
sanitizerect(r: Rect): Rect
{
	scr := screen.image.r;
	r = r.canon();
	# primeiro o tamanho (com overflow de int, dx() pode sair negativo)
	w := r.dx();
	h := r.dy();
	if(w <= 0)
		w = 1;
	if(h <= 0)
		h = 1;
	if(w > scr.dx())
		w = scr.dx();
	if(h > scr.dy())
		h = scr.dy();
	# Uma janela inteira alem do canto inferior direito e' o "minimizar"
	# dos clientes wmclient (acme): eles nao tem unmap como o Tk e tiram
	# a janela do caminho assim, voltando com outro reshape no untask.
	# Encaixar na tela deixava a janela atravessada no canto.
	if(r.min.x >= scr.max.x && r.min.y >= scr.max.y){
		r.min = scr.max;
		r.max = r.min.add((w, h));
		return r;
	}
	# depois a origem, para o retangulo caber inteiro na tela
	if(r.min.x < scr.min.x)
		r.min.x = scr.min.x;
	if(r.min.y < scr.min.y)
		r.min.y = scr.min.y;
	if(r.min.x > scr.max.x - w)
		r.min.x = scr.max.x - w;
	if(r.min.y > scr.max.y - h)
		r.min.y = scr.max.y - h;
	r.max.x = r.min.x + w;
	r.max.y = r.min.y + h;
	return r;
}

reshape(c: ref Client, tag: string, r: Rect): string
{
	orig := r;
	r = sanitizerect(r);
	if(!r.eq(orig))
		sys->print("wm: rect sanitizado %s -> %s (id=%d tag=%q)\n",
			r2s(orig), r2s(r), c.id, tag);
	w := c.window(tag);
	if(w == nil && dockc == nil && (f := fitof(c, tag)) != nil){
		# minimised while the keyboard was up, back now that it is not
		if(r.eq(f.new))
			r = f.old;
		forgetfit(c);
	}
	# Um reshape para o MESMO retangulo nao muda o z-order.  Sem isto o
	# `update' que o tkclient faz no haskbdfocus reenviava o !reshape do
	# About quando o foco ia para a janela do Log, e o About subia na
	# frente da janela que o usuario acabou de abrir (o Log aparecia
	# cortado atras dele).
	same := w != nil && w.r.eq(r);
	# if window hasn't changed size, then just change its origin and use the same image.
	if((c.flags & Fixedorigin) == 0 && w != nil && w.r.size().eq(r.size())){
		c.setorigin(tag, r.min);
	} else {
		img := screen.newwindow(r, Draw->Refbackup, Draw->Nofill);
		if(img == nil)
			return sys->sprint("window creation failed: %r");
		if(c.setimage(tag, img) == -1)
			return "can't do two at once";
	}
	if(!same){
		c.top();
		keepdock(c);
	}
	return nil;
}

sweep(ptr: chan of ref Pointer, r: Rect, offset: Point, borders: array of ref Image, move, show: int, min: Point): Rect
{
	while((p := <-ptr).buttons != 0){
		xy := p.xy.sub(offset);
		if(move&Minx)
			r.min.x = xy.x;
		if(move&Miny)
			r.min.y = xy.y;
		if(move&Maxx)
			r.max.x = xy.x;
		if(move&Maxy)
			r.max.y = xy.y;
		showborders(borders, r, show);
	}
	r = r.canon();
	if(r.min.y < screen.image.r.min.y){
		r.min.y = screen.image.r.min.y;
		r = r.canon();
	}
	if(r.dx() < min.x){
		if(move & Maxx)
			r.max.x = r.min.x + min.x;
		else
			r.min.x = r.max.x - min.x;
	}
	if(r.dy() < min.y){
		if(move & Maxy)
			r.max.y = r.min.y + min.y;
		else {
			r.min.y = r.max.y - min.y;
			if(r.min.y < screen.image.r.min.y){
				r.min.y = screen.image.r.min.y;
				r.max.y = r.min.y + min.y;
			}
		}
	}
	return r;
}

showborders(b: array of ref Image, r: Rect, show: int)
{
	r = r.canon();
	b[Sminx] = showborder(b[Sminx], show&Minx,
		(r.min, (r.min.x+Bdwidth, r.max.y)));
	b[Sminy] = showborder(b[Sminy], show&Miny,
		((r.min.x+Bdwidth, r.min.y), (r.max.x-Bdwidth, r.min.y+Bdwidth)));
	b[Smaxx] = showborder(b[Smaxx], show&Maxx,
		((r.max.x-Bdwidth, r.min.y), (r.max.x, r.max.y)));
	b[Smaxy] = showborder(b[Smaxy], show&Maxy,
		((r.min.x+Bdwidth, r.max.y-Bdwidth), (r.max.x-Bdwidth, r.max.y)));
}

showborder(b: ref Image, show: int, r: Rect): ref Image
{
	if(!show)
		return nil;
	if(b != nil && b.r.size().eq(r.size()))
		b.origin(r.min, r.min);
	else
		b = screen.newwindow(r, Draw->Refbackup, Draw->Red);
	return b;
}

r2s(r: Rect): string
{
	return string r.min.x + " " + string r.min.y + " " +
			string r.max.x + " " + string r.max.y;
}

# XXX for consideration:
# do not allow applications to grab the keyboard focus
# unless there is currently no keyboard focus...
# but what about launching a new app from the taskbar:
# surely we should allow that to grab the focus?
setfocus(win: ref Wmclient->Window, new: ref Client)
{
	old := kbdfocus;
	if(old == new)
		return;
	if(new == nil)
		wmclient->win.wmctl("cursor");
	else if(old == nil || old.cursor != new.cursor)
		wmclient->win.wmctl(new.cursor);
	if(new != nil && (new.flags & Kbdstarted) == 0)
		return;
	if(old != nil)
		old.ctl <-= "haskbdfocus 0";
	
	if(new != nil){
		new.ctl <-= "raise";
		new.ctl <-= "haskbdfocus 1";
		kbdfocus = new;
		makeroom(new);
	} else
		kbdfocus = nil;
}

makescreen(img: ref Image): ref Screen
{
	sys->print("wm: allocate...\n");
	# a fill the size of the screen, for the
	# picture; the plain colour if that cannot be had
	fill := img.display.newimage(img.r, img.chans, 0, background);
	if(fill == nil)
		fill = img.display.color(background);
	screen = Screen.allocate(img, fill, 0);
	sys->print("wm: allocate ok\n");
	img.draw(img.r, screen.fill, nil, screen.fill.r.min);
	if(wallpath != nil)
		setwallpaper(wallpath);	# again, for the new size
	sys->print("wm: draw ok\n");
	return screen;
}

kill(pid: int, note: string): int
{
	fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
	if(fd == nil || sys->fprint(fd, "%s", note) < 0)
		return -1;
	return 0;
}

fatal(s: string)
{
	sys->fprint(sys->fildes(2), "wm: %s\n", s);
	kill(sys->pctl(0, nil), "killgrp");
	raise "fail:error";
}

# fit a window rectangle to the available space.
# try to preserve requested location if possible.
# make sure that the window is no bigger than
# the screen, and that its top and left-hand edges
# will be visible at least.
fitrect(w, r: Rect): Rect
{
	if(w.dx() > r.dx())
		w.max.x = w.min.x + r.dx();
	if(w.dy() > r.dy())
		w.max.y = w.min.y + r.dy();
	size := w.size();
	if (w.max.x > r.max.x)
		(w.min.x, w.max.x) = (r.min.x - size.x, r.max.x - size.x);
	if (w.max.y > r.max.y)
		(w.min.y, w.max.y) = (r.min.y - size.y, r.max.y - size.y);
	if (w.min.x < r.min.x)
		(w.min.x, w.max.x) = (r.min.x, r.min.x + size.x);
	if (w.min.y < r.min.y)
		(w.min.y, w.max.y) = (r.min.y, r.min.y + size.y);
	return w;
}

lastrect: Rect;
# find an suitable area for a window
newrect(w, r: Rect): Rect
{
	rl: list of Rect;
	for(z := wmsrv->top(); z != nil; z = z.znext)
		for(wl := z.wins; wl != nil; wl = tl wl)
			rl = (hd wl).r :: rl;
	lastrect = winplace->place(rl, r, lastrect, w.size());
	return lastrect;
}

bufferproc(in, out: chan of string)
{
	h, t: list of string;
	dummyout := chan of string;
	for(;;){
		outc := dummyout;
		s: string;
		if(h != nil || t != nil){
			outc = out;
			if(h == nil)
				for(; t != nil; t = tl t)
					h = hd t :: h;
			s = hd h;
		}
		alt{
		x := <-in =>
			t = x :: t;
		outc <-= s =>
			h = tl h;
		}
	}
}

command(ctxt: ref Draw->Context, args: list of string, sync: chan of string)
{
	# Bypass the optional shell while bringing up graphical applications.
	if(0 && (sh := load Sh Sh->PATH) != nil){
		sh->run(ctxt, "{$*&}" :: args);
		sync <-= nil;
		return;
	}
	fds := list of {0, 1, 2};
	sys->pctl(sys->NEWFD, fds);

	cmd := hd args;
	file := cmd;

	if(len file<4 || file[len file-4:]!=".dis")
		file += ".dis";

	c := load Wm file;
	if(c == nil) {
		err := sys->sprint("%r");
		if(err != "permission denied" && err != "access permission denied" && file[0]!='/' && file[0:2]!="./"){
			c = load Wm "/dis/"+file;
			if(c == nil)
				err = sys->sprint("%r");
		}
		if(c == nil){
			sync <-= sys->sprint("%s: %s\n", cmd, err);
			exit;
		}
	}
	sync <-= nil;
	sys->print("command: calling %s\n", cmd);
	c->init(ctxt, args);
	sys->print("command: returned %s\n", cmd);
}
