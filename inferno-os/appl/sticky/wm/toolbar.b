implement Toolbar;
include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Screen, Display, Image, Rect, Point, Wmcontext, Pointer, Font: import draw;
include "tk.m";
	tk: Tk;
include "tkclient.m";
	tkclient: Tkclient;
include "sh.m";
	shell: Sh;
	Listnode, Context: import shell;
include "string.m";
	str: String;
include "arg.m";
include "daytime.m";
	daytime: Daytime;

myselfbuiltin: Shellbuiltin;

# Interface de um cliente Tk (a mesma de wm/about-orig e wm/about).
Client: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Toolbar: module 
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
	initbuiltin: fn(c: ref Context, sh: Sh): string;
	runbuiltin: fn(c: ref Context, sh: Sh,
			cmd: list of ref Listnode, last: int): string;
	runsbuiltin: fn(c: ref Context, sh: Sh,
			cmd: list of ref Listnode): list of ref Listnode;
	whatis: fn(c: ref Sh->Context, sh: Sh, name: string, wtype: int): string;
	getself: fn(): Shellbuiltin;
};

# The Log keeps this many lines.  A line of a Tk text widget costs about
# 250 bytes of the kernel's main pool (two items, the line, the text), so
# the 1024 lines of the stock window were 260 KB that filled up over the
# first hours of use and looked like a leak (docs/soak.md); 256 lines are
# 65 KB, and more than the 16 KB ring of /dev/log holds.  Trimmed a few
# lines at a time, so that the memory at rest does not swing.
MAXCONSOLELINES:	con 256;
TRIMCONSOLELINES:	con 32;

# opcoes que o consoleproc consulta (ver init)
showlog:	int;	# -L: nao iconifica a janela do Log (bom para depurar boot)
startsh:	int;	# -S: sobe /dis/wm/sh.dis junto com a barra

# execute this if no menu items have been created
# by the init script.
#
# The stock script ran {autoload=std; load $autoload; pctl newpgrp; wm/sh}&,
# but the Sticky's root has no /dis/sh/std.dis: `load std' failed, the
# background block died before wm/sh, and tapping "shell" did nothing.
# wm/sh already does pctl(NEWPGRP) itself, so plain sh is enough.
# `menu' inserts at the top, so the items read (apps, put in first by
# appsmenu), kill, shell, tasks, acme, memory, virgil, about.  kill is at
# the far end of the menu from the start button, where a finger does not
# land on it by accident.  The Log is not
# there: as in the stock toolbar it has its task button on the bar.
# "kill" (rio's Delete) is a request to the wm: the next tap on a window
# ends its program (see Killcmd).  There is no Exit: the window system is the
# Sticky's home, there is nothing under it to go back to.
defaultscript :=
	"{menu about {wm/about-orig &}; menu virgil {wm/virgil &}; menu memory {wm/memory &}; menu acme {acme &}; menu tasks {wm/todo &}; menu shell {wm/sh &}; menu kill {wm-kill}}";

# requests to the toolbar itself, not shell commands (see the exec case)
Kbdcmd: con "wm-kbd";		# show or hide the on-screen keyboard
Killcmd: con "wm-kill";		# the next tap on a window kills its program
MenuItemH: con 23;	# start menu rows: as tall as fits, a finger rather than the font. Tk draws a row 2 px taller than -height, so eight rows and the border take 8*25+1 = 201 of the 208 px above the bar; a taller menu is clamped to the top and covers the start button, and the finger lifting off the button lands on the last item
BarH: con 32;	# the bar (see layout)
Virgilcmd: con "{wm/virgil &}";	# the control panel, from the tray (a block, as the menu sends)
drawctxt: ref Draw->Context;

tbtop: ref Tk->Toplevel;
screenr: Rect;

badmodule(p: string)
{
	sys->fprint(stderr(), "toolbar: cannot load %s: %r\n", p);
	raise "fail:bad module";
}

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys  = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	if(draw == nil)
		badmodule(Draw->PATH);
	tk   = load Tk Tk->PATH;
	if(tk == nil)
		badmodule(Tk->PATH);

	str = load String String->PATH;
	if(str == nil)
		badmodule(String->PATH);
	daytime = load Daytime Daytime->PATH;

	tkclient = load Tkclient Tkclient->PATH;
	if(tkclient == nil)
		badmodule(Tkclient->PATH);
	tkclient->init();

	shell = load Sh Sh->PATH;
	if (shell == nil)
		badmodule(Sh->PATH);
	arg := load Arg Arg->PATH;
	if (arg == nil)
		badmodule(Arg->PATH);

	myselfbuiltin = load Shellbuiltin "$self";
	if (myselfbuiltin == nil)
		badmodule("$self(Shellbuiltin)");

	sys->pctl(Sys->NEWPGRP|Sys->FORKNS, nil);

	sys->bind("#p", "/prog", sys->MREPL);
	sys->bind("#s", "/chan", sys->MBEFORE);

	arg->init(argv);
	arg->setusage("toolbar [-s] [-p] [-L] [-S]");
	startmenu := 1;
#	ownsnarf := (sys->open("/chan/snarf", Sys->ORDWR) == nil);
	ownsnarf := sys->stat("/chan/snarf").t0 < 0;
	while((c := arg->opt()) != 0){
		case c {
		's' =>
			startmenu = 0;
		'p' =>
			ownsnarf = 1;
		'L' =>
			showlog = 1;	# janela do Log visivel no boot
		'S' =>
			startsh = 1;	# sobe /dis/wm/sh.dis (shell na janela)
		* =>
			arg->usage();
		}
	}
	argv = arg->argv();
	arg = nil;

	if (ctxt == nil){
		sys->fprint(sys->fildes(2), "toolbar: must run under a window manager\n");
		raise "fail:no wm";
	}

	exec := chan of string;
	task := chan of string;
	drawctxt = ctxt;

	tbtop = toolbar(ctxt, startmenu, exec, task);
	powerkeyd(ctxt);
	tkclient->startinput(tbtop, "ptr" :: "control" :: nil);
	layout(tbtop);
	trayinit(tbtop);
	trayc := chan of int;
	spawn trayticker(trayc);

	shctxt := Context.new(ctxt);
	shctxt.addmodule("wm", myselfbuiltin);

	snarfIO: ref Sys->FileIO;
	if(ownsnarf){
		snarfIO = sys->file2chan("/chan", "snarf");
		if(snarfIO == nil)
			fatal(sys->sprint("cannot make /chan/snarf: %r"));
	}else
		snarfIO = ref Sys->FileIO(chan of (int, int, int, Sys->Rread), chan of (int, array of byte, int, Sys->Rwrite));
	sync := chan of string;
	spawn consoleproc(ctxt, sync);
	if ((err := <-sync) != nil)
		fatal(err);
	# O console ja' esta' iconificado e fora do vidro (o consoleproc so'
	# responde depois de drenar o unmap).  Antes o About classico subia
	# aqui, sozinho; agora ele e' o item "about" do menu (defaultscript),
	# mas a segunda espera continua: qualquer cliente que entre depois
	# (o shell do -S, um item do menu) nao pode nascer coberto pela
	# janela do Log (400x204 em 0,0) -- o wm decide o toque pelo
	# framebuffer e o primeiro toque iria para o Log.
	if ((err2 := <-sync) != nil)
		fatal(err2);

	# -S: o shell na janela (appl/wm/sh.b) sobe junto com a barra.  E' o
	# modo "shell no boot" (`make image INITMOD=/dis/wm/wmsh.dis`); no
	# boot normal (wmstart) ele fica no menu "shell".
	if(startsh){
		if((wmsh := load Client "/dis/wm/sh.dis") != nil)
			spawn wmsh->init(ctxt, "/dis/wm/sh.dis" :: nil);
		else
			sys->print("toolbar: cannot load /dis/wm/sh.dis: %r\n");
	}

	setupfinished := chan of int;
	donesetup := 0;
	spawn setup(shctxt, setupfinished);

	snarf: array of byte;
	lastbuttons := 0;
#	write("/prog/"+string sys->pctl(0, nil)+"/ctl", "restricted"); # for testing
	for(;;) alt{
	k := <-tbtop.ctxt.kbd =>
		tk->keyboard(tbtop, k);
	m := <-tbtop.ctxt.ptr =>
		# a press may open the start menu: bring Apps > up to date first
		if(m.buttons != 0 && lastbuttons == 0 && donesetup)
			appsmenu();
		lastbuttons = m.buttons;
		tk->pointer(tbtop, *m);
	s := <-tbtop.ctxt.ctl or
	s = <-tbtop.wreq =>
		wmctl(tbtop, s);
	n := <-trayc =>
		traytick(tbtop, n);
	s := <-exec =>
		case trimcmd(s) {
		Kbdcmd =>
			togglekbd(ctxt);
			continue;
		Killcmd =>
			# the wm takes the next tap and says "kill 1" / "kill 0"
			# back as a control event (wmctl below)
			tkclient->wmctl(tbtop, "kill");
			continue;
		}
		# guard against parallel access to the shctxt environment
		if (donesetup){
			{
				copied := chan of int;
				spawn menurun(shctxt, s, copied);
				<-copied;
			} exception e {
			"out of memory*" =>
				sys->print("toolbar: %s\n", e);
			}
		}
	detask := <-task =>
		deiconify(detask);
	(off, data, nil, wc) := <-snarfIO.write =>
		if(wc == nil)
			break;
		if (off == 0)			# write at zero truncates
			snarf = data;
		else {
			if (off + len data > len snarf) {
				nsnarf := array[off + len data] of byte;
				nsnarf[0:] = snarf;
				snarf = nsnarf;
			}
			snarf[off:] = data;
		}
		wc <-= (len data, "");
	(off, nbytes, nil, rc) := <-snarfIO.read =>
		if(rc == nil)
			break;
		if (off >= len snarf) {
			rc <-= (nil, "");		# XXX alt
			break;
		}
		e := off + nbytes;
		if (e > len snarf)
			e = len snarf;
		rc <-= (snarf[off:e], "");	# XXX alt
	donesetup = <-setupfinished =>
		;	
	}
}

# A command of the start menu, away from the bar: in a process group of its
# own, since the wm ends a program by its group and one that makes none
# (the About did not) took the bar with it; and with only the standard
# descriptors, not a copy of the bar's connection to the wm.  It runs in a
# copy of the shell context: what it assigns is not seen by the next one.
menurun(shctxt: ref Context, s: string, copied: chan of int)
{
	sys->pctl(Sys->NEWPGRP|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	c: ref Context;
	{
		c = shctxt.copy(1);
	} exception e {
	"*" =>
		sys->print("toolbar: menu: %s\n", e);
	}
	copied <-= 1;
	if(c == nil)
		return;
	{
		c.run(ref Listnode(nil, s) :: nil, 0);
	} exception {
	"fail:*" =>	;
	}
}

wmctl(top: ref Tk->Toplevel, c: string)
{
	args := str->unquoted(c);
	if(args == nil)
		return;
	n := len args;

	case hd args{
	"request" =>
		# request clientid args...
		if(n < 3)
			return;
		args = tl args;
		clientid := hd args;
		args = tl args;
		err := handlerequest(clientid, args);
		if(err != nil)
			sys->fprint(sys->fildes(2), "toolbar: bad wmctl request %#q: %s\n", c, err);
	"newclient" =>
		# newclient id
		;
	"delclient" =>
		# delclient id
		# The client is gone: drop its button, with no untask to send
		# (the wm answered that with "no such client").
		tk->cmd(tbtop, "destroy .toolbar." + hd tl args);
		cmd(tbtop, "update");
	"kill" =>
		# kill 1|0: the wm waits for the tap of the menu's "kill"
		killhint(top, n > 1 && int hd tl args);
	"tapout" =>
		# a tap on another client after one on the bar: a menu still up
		# would take the next tap on the start button to close
		cmd(tbtop, ".m unpost; update");
	"rect" =>
		tkclient->wmctl(top, c);
		layout(top);
	* =>
		tkclient->wmctl(top, c);
	}
}

handlerequest(clientid: string, args: list of string): string
{
	n := len args;
	case hd args {
	"task" =>
		# task name
		if(n != 2)
			return "no task label given";
		iconify(clientid, hd tl args);
	"untask" or
	"unhide" =>
		deiconify(clientid);
	* =>
		return "unknown request";
	}
	return nil;
}

# While "kill" waits for its tap, the bar says so where the task buttons
# are, with a Cancel button.  The wm takes that tap itself: a tap
# anywhere on the bar (or on the desktop) gives up, so the button needs
# no command; it is there to say so.
killhint(top: ref Tk->Toplevel, on: int)
{
	tk->cmd(top, "destroy .toolbar.killhint .toolbar.killcancel");
	if(on){
		cmd(top, "label .toolbar.killhint -text {Tap to kill} -borderwidth 0");
		cmd(top, "button .toolbar.killcancel -text Cancel -takefocus 0");
		cmd(top, "pack .toolbar.killhint -side left -fill y -padx 6");
		cmd(top, "pack .toolbar.killcancel -side left -fill y");
	}
	cmd(top, "update");
}

iconify(id, label: string)
{
	label = condenselabel(label);
	e := tk->cmd(tbtop, "button .toolbar." +id+" -command {send task "+id+"} -takefocus 0");
	cmd(tbtop, ".toolbar." +id+" configure -text '" + label);
	if(e[0] != '!')
		cmd(tbtop, "pack .toolbar."+id+" -side left -fill y");
	cmd(tbtop, "update");
}

deiconify(id: string)
{
	e := tk->cmd(tbtop, "destroy .toolbar."+id);
	if(e == nil){
		tkclient->wmctl(tbtop, sys->sprint("ctl %q untask", id));
		tkclient->wmctl(tbtop, sys->sprint("ctl %q kbdfocus 1", id));
	}
	cmd(tbtop, "update");
}

layout(top: ref Tk->Toplevel)
{
	r := top.screenr;
	# A barra classica tem 32 px: e' a altura do vitasmall.bit (o icone
	# do botao "start").  O tree usava a altura do botao .b em telas com
	# menos de 480 px, mas aqui o painel e' 400x240 e o icone de 32 px
	# ficava cortado em 18 px -- a barra some e so' sobra o texto.
	h := BarH;
	cmd(top, ". configure -x " + string r.min.x +
			" -y " + string (r.max.y - h) +
			" -width " + string r.dx() +
			" -height " + string h);
	cmd(top, "update");
	tkclient->onscreen(tbtop, "exact");
}

toolbar(ctxt: ref Draw->Context, startmenu: int,
		exec, task: chan of string): ref Tk->Toplevel
{
	(tbtop, nil) = tkclient->toplevel(ctxt, nil, nil, Tkclient->Plain);
	screenr = tbtop.screenr;

	cmd(tbtop, "button .b -text {XXX}");
	cmd(tbtop, "pack propagate . 0");

	tk->namechan(tbtop, exec, "exec");
	tk->namechan(tbtop, task, "task");
	cmd(tbtop, "frame .toolbar");
	if (startmenu) {
		# Sem -menu ainda: o menu so' e' ligado ao botao no fim do setup(),
		# ja' com os itens.  Um clique antes disso postava o .m vazio (2 px)
		# abaixo do botao; quando os itens chegavam o wm o encaixava na
		# tela por cima da barra, e o clique seguinte no botao caia no Exit.
		cmd(tbtop, "menubutton .toolbar.start -borderwidth 0 -bitmap vitasmall.bit");
		cmd(tbtop, "pack .toolbar.start -side left");
	}
	# a hairline over the bar: on the paper themes the desktop and the
	# bar are both white
	cmd(tbtop, "frame .rule -height 1 -bg black");
	cmd(tbtop, "pack .rule -fill x");
	cmd(tbtop, "pack .toolbar -fill x");
	cmd(tbtop, "menu .m");
	return tbtop;
}

setup(shctxt: ref Context, finished: chan of int)
{
	ctxt := shctxt.copy(0);
	ctxt.run(shell->stringlist2list("run"::"/lib/wmsetup"::nil), 0);
	# if no items in menu, then create some.
	e := tk->cmd(tbtop, ".m type 0");
	if (e == nil || (len e > 0 && e[0] == '!'))
		ctxt.run(shell->stringlist2list(defaultscript::nil), 0);
	appsmenu();
	sys->print("toolbar: menu last index=%q\n", tk->cmd(tbtop, ".m index end"));
	tk->cmd(tbtop, ".toolbar.start configure -menu .m");	# sem startmenu nao existe
	cmd(tbtop, "update");
	finished <-= 1;
}

condenselabel(label: string): string
{
	if(len label > 15){
		new := "";
		l := 0;
		while(len label > 15 && l < 3) {
			new += label[0:15]+"\n";
			label = label[15:];
			for(v := 0; v < len label; v++)
				if(label[v] != ' ')
					break;
			label = label[v:];
			l++;
		}
		label = new + label;
	}
	return label;
}

initbuiltin(ctxt: ref Context, nil: Sh): string
{
	if (tbtop == nil) {
		sys = load Sys Sys->PATH;
		sys->fprint(sys->fildes(2), "wm: cannot load wm as a builtin\n");
		raise "fail:usage";
	}
	ctxt.addbuiltin("menu", myselfbuiltin);
	ctxt.addbuiltin("delmenu", myselfbuiltin);
	ctxt.addbuiltin("error", myselfbuiltin);
	return nil;
}

whatis(nil: ref Sh->Context, nil: Sh, nil: string, nil: int): string
{
	return nil;
}

runbuiltin(c: ref Context, sh: Sh,
			cmd: list of ref Listnode, nil: int): string
{
	case (hd cmd).word {
	"menu" =>	return builtin_menu(c, sh, cmd);
	"delmenu" =>	return builtin_delmenu(c, sh, cmd);
	}
	return nil;
}

runsbuiltin(nil: ref Context, nil: Sh,
			nil: list of ref Listnode): list of ref Listnode
{
	return nil;
}

stderr(): ref Sys->FD
{
	return sys->fildes(2);
}

word(ln: ref Listnode): string
{
	if (ln.word != nil)
		return ln.word;
	if (ln.cmd != nil)
		return shell->cmd2string(ln.cmd);
	return nil;
}

menupath(title: string): string
{
	mpath := ".m."+title;
	for(j := 0; j < len mpath; j++)
		if(mpath[j] == ' ')
			mpath[j] = '_';
	return mpath;
}

builtin_menu(nil: ref Context, nil: Sh, argv: list of ref Listnode): string
{
	n := len argv;
	if (n < 3 || n > 4) {
		sys->fprint(stderr(), "usage: menu topmenu [ secondmenu ] command\n");
		raise "fail:usage";
	}
	primary := (hd tl argv).word;
	argv = tl tl argv;

	if (n == 3) {
		w := word(hd argv);
		if (len w == 0)
			cmd(tbtop, ".m insert 0 separator");
		else
			cmd(tbtop, ".m insert 0 command -label " + tk->quote(primary) +
				" -height " + string MenuItemH + " -command {send exec " + w + "}");
	} else {
		secondary := (hd argv).word;
		argv = tl argv;

		mpath := menupath(primary);
		e := tk->cmd(tbtop, mpath+" cget -width");
		if(e[0] == '!') {
			cmd(tbtop, "menu "+mpath);
			cmd(tbtop, ".m insert 0 cascade -label "+tk->quote(primary)+" -menu "+mpath);
		}
		w := word(hd argv);
		if (len w == 0)
			cmd(tbtop, mpath + " insert 0 separator");
		else
			cmd(tbtop, mpath+" insert 0 command -label "+tk->quote(secondary)+
				" -command {send exec "+w+"}");
	}
	return nil;
}

builtin_delmenu(nil: ref Context, nil: Sh, nil: list of ref Listnode): string
{
	delmenu(".m");
	cmd(tbtop, "menu .m");
	return nil;
}

delmenu(m: string)
{
	for (i := int cmd(tbtop, m + " index end"); i >= 0; i--)
		if (cmd(tbtop, m + " type " + string i) == "cascade")
			delmenu(cmd(tbtop, m + " entrycget " + string i + " -menu"));
	cmd(tbtop, "destroy " + m);
}

# The start menu's "apps >": the apps installed from Virgil's catalog
# (lib/sysupdate: /n/sd/apps, then /data/apps), each started by
# /dis/app.dis, and at the bottom "Get apps..." for the catalog.  It is
# remade only when the folders change, checked at each press on the bar:
# a listing of /data (RAM) and of the card, no polling.
APPDIRS: con "/n/sd/apps /data/apps";
Appsmenu: con ".m.apps";
appskey := "-";

appsmenu()
{
	(nil, dirs) := sys->tokenize(APPDIRS, " ");
	key := "";
	names: list of (string, string);	# (dir, name)
	for(; dirs != nil; dirs = tl dirs){
		fd := sys->open(hd dirs, Sys->OREAD);
		if(fd == nil)
			continue;
		for(;;){
			(n, d) := sys->dirread(fd);
			if(n <= 0)
				break;
			for(i := 0; i < n; i++)
				if(d[i].mode & Sys->DMDIR){
					key += sys->sprint("%s/%s %ud %bud\n", hd dirs, d[i].name, d[i].mtime, d[i].qid.path);
					names = (hd dirs, d[i].name) :: names;
				}
		}
	}
	if(key == appskey)
		return;
	appskey = key;

	# (title, name), sorted by title; the card's copy wins a name
	apps: list of (string, string);
	seen: list of string;
	for(; names != nil; names = tl names){
		(dir, name) := hd names;
		if(dir == "/n/sd/apps")
			seen = name :: seen;
	}
	(nil, dirs) = sys->tokenize(APPDIRS, " ");
	for(; dirs != nil; dirs = tl dirs){
		fd := sys->open(hd dirs, Sys->OREAD);
		if(fd == nil)
			continue;
		for(;;){
			(n, d) := sys->dirread(fd);
			if(n <= 0)
				break;
			for(i := 0; i < n; i++){
				name := d[i].name;
				if((d[i].mode & Sys->DMDIR) == 0 || !goodapp(name) ||
				   hd dirs != "/n/sd/apps" && inlist(name, seen))
					continue;
				title := apptitle(hd dirs+"/"+name);
				if(title != nil)
					apps = inserttitle((title, name), apps);
			}
		}
	}

	if(tk->cmd(tbtop, Appsmenu+" cget -width")[0] == '!'){
		cmd(tbtop, "menu "+Appsmenu);
		# the first row of the start menu
		cmd(tbtop, ".m insert 0 cascade -label apps -height "+string MenuItemH+" -menu "+Appsmenu);
	}else
		cmd(tbtop, Appsmenu+" delete 0 end");
	n := 0;
	for(; apps != nil; apps = tl apps){
		(title, name) := hd apps;
		cmd(tbtop, Appsmenu+" add command -label "+tk->quote(title)+appsitem(n++)+
			" -command {send exec {app "+name+" &}}");
	}
	cmd(tbtop, Appsmenu+" add command -label {Get apps...}"+appsitem(n)+
		" -command {send exec {wm/virgil apps &}}");
}

# The options of the nth row of the apps menu: a list taller than the space
# above the bar goes on in another column, where a finger can reach it.
appsitem(n: int): string
{
	s := " -height "+string MenuItemH;
	rows := (screenr.dy() - BarH - 2) / (MenuItemH + 2);	# 2: the menu's border, and a row's
	if(n > 0 && n % rows == 0)
		s += " -columnbreak 1";
	return s;
}

# the title in an installed app's meta file (lib/sysupdate's readmeta):
# the name when it has none, nil when it is not an app (no run line)
apptitle(dir: string): string
{
	fd := sys->open(dir+"/app", Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[4096] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	run := 0;
	title: string;
	(nil, lines) := sys->tokenize(string buf[0:n], "\n");
	for(; lines != nil; lines = tl lines){
		l := hd lines;
		if(len l > 4 && l[0:4] == "run ")
			run = 1;
		else if(len l > 6 && l[0:6] == "title ")
			title = l[6:];
	}
	if(!run)
		return nil;
	if(title == nil){
		(nil, f) := sys->tokenize(dir, "/");
		for(; tl f != nil; f = tl f)
			;
		title = hd f;
	}
	return title;
}

goodapp(s: string): int
{
	if(s == nil || len s > 32)
		return 0;
	for(i := 0; i < len s; i++){
		c := s[i];
		if(!(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_'))
			return 0;
	}
	return 1;
}

inlist(s: string, l: list of string): int
{
	for(; l != nil; l = tl l)
		if(hd l == s)
			return 1;
	return 0;
}

inserttitle(a: (string, string), l: list of (string, string)): list of (string, string)
{
	if(l == nil)
		return a :: nil;
	(t, nil) := a;
	(u, nil) := hd l;
	if(str->tolower(t) <= str->tolower(u))
		return a :: l;
	return hd l :: inserttitle(a, tl l);
}

getself(): Shellbuiltin
{
	return myselfbuiltin;
}

cmd(top: ref Tk->Toplevel, c: string): string
{
	s := tk->cmd(top, c);
	if (s != nil && s[0] == '!')
		sys->fprint(stderr(), "tk error on %#q: %s\n", c, s);
	return s;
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

con_cfg := array[] of
{
	"frame .cons",
	"scrollbar .cons.scroll -command {.cons.t yview}",
	"text .cons.t -width 60w -height 15w -bg white "+
		"-fg black -font /fonts/misc/latin1.6x13.font "+
		"-yscrollcommand {.cons.scroll set}",
	"pack .cons.scroll -side left -fill y",
	"pack .cons.t -fill both -expand 1",
	"pack .cons -expand 1 -fill both",
	"pack propagate . 0",
	"update"
};
nlines := 0;		# transcript length

# Processa os pedidos de janela do Tk que ja' estao na fila (o `. unmap'
# do iconify gera um "delete ." que tira a janela do wm).  Sem isto o
# pedido so' seria visto no laco principal, depois de o toolbar criar o
# About -- e a janela do console cobriria o About por um instante.
drain(top: ref Tk->Toplevel)
{
	for(;;){
		done := 0;
		alt {
		c := <-top.wreq =>
			tkclient->wmctl(top, c);
		c := <-top.ctxt.ctl =>
			tkclient->wmctl(top, c);
		* =>
			done = 1;
		}
		if(done)
			break;
	}
}

consoleproc(ctxt: ref Draw->Context, sync: chan of string)
{
	iostdout := sys->file2chan("/chan", "wmstdout");
	if(iostdout == nil){
		sync <-= sys->sprint("cannot make /chan/wmstdout: %r");
		return;
	}
	iostderr := sys->file2chan("/chan", "wmstderr");
	if(iostderr == nil){
		sync <-= sys->sprint("cannot make /chan/wmstdout: %r");
		return;
	}

	sync <-= nil;

	(top, titlectl) := tkclient->toplevel(ctxt, "", "Log", tkclient->Appl); 
	for(i := 0; i < len con_cfg; i++)
		cmd(top, con_cfg[i]);

	# Sticky: the stock window is sized by its text (60w x 15w) and comes
	# out wider than the 400 px screen, half of it off the glass.  Same
	# widgets, but the window fills the area above the bar.
	cmd(top, ". configure -x " + string top.screenr.min.x +
			" -y " + string top.screenr.min.y +
			" -width " + string (top.screenr.dx() - 2) +
			" -height " + string (top.screenr.dy() - 36) + "; update");

	tkclient->startinput(top, "ptr"::"kbd"::nil);
	tkclient->onscreen(top, "onscreen");
	if(!showlog){
		tkclient->wmctl(top, "task");
		# Sticky: handle the `delete .' the iconify queued now, so the
		# next client (spawned after the second sync) is never covered by this
		# window for a moment.
		drain(top);
	}
	sync <-= nil;

	# The kernel console too: the same lines as the UART, with their
	# timestamps (/dev/log, a 16 KB ring; see os/esp32s3/klog.c).
	klogc := chan of string;
	spawn klogreader(klogc);

	for(;;) alt {
	s := <-klogc =>
		logappend(top, s);
	c := <-titlectl or
	c = <-top.wreq or
	c = <-top.ctxt.ctl =>
		if(c == "exit")
			c = "task";
		tkclient->wmctl(top, c);
	c := <-top.ctxt.kbd =>
		tk->keyboard(top, c);
	p := <-top.ctxt.ptr =>
		tk->pointer(top, *p);
	(nil, nil, nil, rc) := <-iostdout.read =>
		if(rc != nil)
			rc <-= (nil, "inappropriate use of file");
	(nil, nil, nil, rc) := <-iostderr.read =>
		if(rc != nil)
			rc <-= (nil, "inappropriate use of file");
	(nil, data, nil, wc) := <-iostdout.write =>
		conout(top, data, wc);
	(nil, data, nil, wc) := <-iostderr.write =>
		conout(top, data, wc);
		if(wc != nil)
			tkclient->wmctl(top, "untask");
	}
}

conout(top: ref Tk->Toplevel, data: array of byte, wc: Sys->Rwrite)
{
	if(wc == nil)
		return;
	alt{
	wc <-= (len data, nil) =>;
	* =>;
	}
	logappend(top, string data);
}

# /dev/log from the oldest line still in the ring, then each new one: the
# read blocks in the kernel until something is printed.  The ring already
# leaves out the lines the Log's own drawing would cause (the epd refresh
# report), so showing it cannot feed back.
klogreader(c: chan of string)
{
	fd := sys->open("/dev/log", Sys->OREAD);
	if(fd == nil)
		return;
	buf := array[Sys->ATOMICIO] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		c <-= string buf[0:n];
}

logappend(top: ref Tk->Toplevel, s: string)
{
	tk->cmd(top, ".cons.t insert end '"+ s);

	for(i := 0; i < len s; i++)
		if(s[i] == '\n')
			nlines++;
	if(nlines > MAXCONSOLELINES){
		over := nlines - MAXCONSOLELINES + TRIMCONSOLELINES;
		cmd(top, ".cons.t delete 1.0 " + string (over+1) + ".0; update");
		nlines -= over;
	}

	tk->cmd(top, ".cons.t see end; update");
}

# "{wm-kbd}" (a menu block) and "wm-kbd" name the same request
trimcmd(s: string): string
{
	while(s != nil && (s[0] == '{' || s[0] == ' '))
		s = s[1:];
	while(s != nil && (s[len s-1] == '}' || s[len s-1] == ' ' || s[len s-1] == '\n'))
		s = s[0:len s-1];
	return s;
}

#
# -- the on-screen keyboard -------------------------------------------------
#
# wm/keyboard serves /chan/keyboard while it runs (it shares this
# namespace: the toolbar starts it).  "toggle" there hides it (the
# program ends and the wm takes the dock back); when the file is not
# there the keyboard is not running and the button starts it.
#
togglekbd(ctxt: ref Draw->Context)
{
	if((fd := sys->open("/chan/keyboard", Sys->OWRITE)) != nil &&
	   sys->fprint(fd, "toggle") > 0)
		return;
	kbd := load Client "/dis/wm/keyboard.dis";
	if(kbd == nil){
		sys->print("toolbar: cannot load /dis/wm/keyboard.dis: %r\n");
		return;
	}
	spawn kbdrun(kbd, ctxt);
}

# The power menu (holding the Power key; /dis/wm/power.dis, from the
# light-sleep work): a daemon that waits on /dev/powerkey, started here
# because it needs the wm's context.  Absent from the image: nothing.
powerkeyd(ctxt: ref Draw->Context)
{
	(ok, nil) := sys->stat("/dis/wm/power.dis");
	if(ok < 0)
		return;
	p := load Client "/dis/wm/power.dis";
	if(p == nil){
		sys->print("toolbar: cannot load /dis/wm/power.dis: %r\n");
		return;
	}
	spawn powerrun(p, ctxt);
}

powerrun(p: Client, ctxt: ref Draw->Context)
{
	sys->pctl(Sys->NEWPGRP|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	{
		p->init(ctxt, "power" :: "-d" :: nil);
	}exception e{
	"*" =>
		sys->print("toolbar: wm/power: %s\n", e);
	}
}

kbdrun(kbd: Client, ctxt: ref Draw->Context)
{
	{
		kbd->init(ctxt, "keyboard" :: nil);
	} exception e {
	"*" =>
		sys->print("toolbar: keyboard: %s\n", e);
	}
}

#
# -- the tray: status icons and the clock -------------------------------------
#
# The right end of the bar, one Tk label whose image is drawn here: from
# right to left the clock, the battery, then only what is worth knowing
# about (non-invasive: an icon appears when the thing it stands for is
# there or on, and is simply absent otherwise):
#
#   battery    /dev/battery (BQ27220): percent=N, status=charging
#   Wi-Fi      /net/ether0/ifstats: shown when there is a card; the bars
#              come from rssi, an empty fan when the link is down
#   sound      /dev/buttonsinfo "sound 1": the tick is on
#   microSD    /dev/sd0ctl with a type other than none
#   cftunnel   /tmp/cftunnel (pid and edge connections; see vt history)
#
# Every reading is a file the kernel or a program already keeps; nothing
# probes hardware.  The image is redrawn, and the e-ink updated, only
# when what it shows changed: the clock once a minute, the rest when a
# value crosses what its icon can show.  Ink is drawn through a 1-bit
# mask, so the tray takes the bar's colour in every theme.  A tap on the
# tray opens Virgil, the control panel.
#
# The keyboard button sits left of the tray.
#
Tray: adt {
	clk:	string;
	battpct:	int;	# -1 no gauge
	charging:	int;
	wifi:	int;	# -2 no card, -1 link down, 1..4 bars
	sound:	int;
	sd:	int;
	cf:	int;	# 0 not running, 1 connecting, 2 connected
	font:	ref Draw->Font;
	u:	int;	# magnification: 2 on the 800x480 logical screen
	key:	string;	# what the image shows now
};
tray: ref Tray;

ClockMin: con 1577836800;	# below 2020-01-01 there is no wall time
RssiHyst: con 3;

trayinit(top: ref Tk->Toplevel)
{
	tray = ref Tray("", -1, 0, -2, 0, 0, 0, nil, 1, "");
	if(top.screenr.dy() >= 480)
		tray.u = 2;
	fname := "/fonts/lucidasans/latin1.10.font";
	if(tray.u > 1)
		fname = "/fonts/lucidasans/latin1.13.font";
	tray.font = Font.open(top.display, fname);
	if(tray.font == nil)
		tray.font = Font.open(top.display, "*default*");

	cmd(top, "image create bitmap trayimg");
	cmd(top, "image create bitmap kbdimg");
	(i, m) := iconimage(top.display, IcKbd, tray.u);
	tk->putimage(top, "kbdimg", i, m);
	# the keyboard button is a finger-sized target of its own (48 wide,
	# the bar's full height), ruled off from the tray: with only the
	# icon to hit, a tap beside it landed on the tray and opened Virgil
	# a label run on the finger's release, as the tray is: a Tk button
	# fires only when press and release both land on it, and the touch
	# panel's release drifts off a small target
	cmd(top, "label .toolbar.kbd -image kbdimg -borderwidth 0 -width "+string (48*tray.u));
	cmd(top, "bind .toolbar.kbd <ButtonRelease-1> {send exec " + Kbdcmd + "}");
	cmd(top, "frame .toolbar.kbdrule -width 1 -bg black");
	cmd(top, "frame .toolbar.kbdrule2 -width 1 -bg black");
	cmd(top, "label .toolbar.tray -image trayimg -borderwidth 0");
	cmd(top, "bind .toolbar.tray <ButtonRelease-1> {send exec " + Virgilcmd + "}");
	cmd(top, "pack .toolbar.tray -side right -fill y -padx 6");
	cmd(top, "pack .toolbar.kbdrule -side right -fill y");
	cmd(top, "pack .toolbar.kbd -side right -fill y");
	cmd(top, "pack .toolbar.kbdrule2 -side right -fill y");
	traypoll(3);
	traydraw(top);
}

# n: bit 0 clock, bit 1 the fast status (Wi-Fi, sound, cftunnel), bit 2
# the slow one (battery, microSD)
trayticker(c: chan of int)
{
	for(i := 1;; i++){
		sys->sleep(10*1000);
		n := 2;
		if(i % 2 == 0)
			n |= 1;
		if(i % 6 == 0)
			n |= 4;
		c <-= n;
	}
}

traytick(top: ref Tk->Toplevel, n: int)
{
	traypoll(n);
	traydraw(top);
}

traypoll(n: int)
{
	tray.clk = nowclock();
	if(n & 2)
		statpoll();
	if(n & 4 || tray.key == ""){
		battpoll();
		sdpoll();
	}
}

traykey(): string
{
	return sys->sprint("%s %d %d %d %d %d %d", tray.clk, tray.battpct, tray.charging,
		tray.wifi, tray.sound, tray.sd, tray.cf);
}

traydraw(top: ref Tk->Toplevel)
{
	k := traykey();
	if(k == tray.key)
		return;
	tray.key = k;

	# the items, left to right
	icons: list of array of string;
	if(tray.cf == 2)
		icons = IcCloud :: icons;
	else if(tray.cf == 1)
		icons = IcCloudOff :: icons;
	if(tray.sd)
		icons = IcSd :: icons;
	if(tray.sound == 1)
		icons = IcSpk :: icons;
	case tray.wifi {
	-1 =>	icons = wifiicon(0) :: icons;
	1 to 4 =>	icons = wifiicon(tray.wifi) :: icons;
	}
	bpct := "";
	if(tray.battpct >= 0){
		bpct = string tray.battpct + "%";
		if(tray.charging)
			icons = IcBolt :: icons;
		icons = batticon(tray.battpct) :: icons;
	}
	# icons is now right to left; reverse it
	ltr: list of array of string;
	for(; icons != nil; icons = tl icons)
		ltr = hd icons :: ltr;

	u := tray.u;
	gap := 6;
	h := 32 * u;
	w := 0;
	for(l := ltr; l != nil; l = tl l)
		w += (iconw(hd l) + gap) * u;
	tw := 0;
	if(bpct != "")
		tw += tray.font.width(bpct) + 4*u;
	cw := tray.font.width(tray.clk);
	w += tw + gap*u + cw;
	if(w < 1)
		w = 1;

	d := top.display;
	mask := d.newimage(Rect((0, 0), (w, h)), Draw->GREY1, 0, Draw->Black);
	ink := d.newimage(Rect((0, 0), (w, h)), Draw->GREY1, 0, Draw->Black);
	if(mask == nil || ink == nil)
		return;
	x := 0;
	for(l = ltr; l != nil; l = tl l){
		ic := hd l;
		putimgicon(mask, ic, x, (h - len ic * u) / 2, u);
		x += iconw(ic) * u + gap * u;
	}
	# the percent goes right after the gauge, the last icon
	if(bpct != ""){
		x -= gap * u - 3*u;
		mask.text((x, (h - tray.font.height) / 2), d.white, (0, 0), tray.font, bpct);
		x += tray.font.width(bpct) + gap*u;
	}
	mask.text((x, (h - tray.font.height) / 2), d.white, (0, 0), tray.font, tray.clk);
	tk->putimage(top, "trayimg", ink, mask);
	cmd(top, ".toolbar.tray configure -image trayimg; update");
}

iconw(ic: array of string): int
{
	w := 0;
	for(r := 0; r < len ic; r++)
		if(len ic[r] > w)
			w = len ic[r];
	return w;
}

# set the mask bits of icon ic at (x0, y0), each pixel u x u.
# writepixels lays the data out on the image's own bytes: the first byte
# of a row is the one holding pixel x0, so the icon starts off = x0&7
# bits into it, and a row is as many bytes as the rectangle touches.
# With bpl = (w+7)/8 and the icon at bit 0, an icon at an x0 that is not
# a multiple of 8 came out shifted, and when it crossed one byte more
# the buffer was short and nothing was drawn (the Wi-Fi fan vanished
# beside the microSD icon).
putimgicon(m: ref Draw->Image, ic: array of string, x0, y0, u: int)
{
	w := iconw(ic) * u;
	h := len ic * u;
	off := x0 & 7;
	bpl := (off + w + 7) / 8;
	buf := array[bpl * h] of { * => byte 0 };
	for(r := 0; r < len ic; r++){
		row := ic[r];
		for(c := 0; c < len row; c++){
			if(row[c] != '#')
				continue;
			for(dy := 0; dy < u; dy++)
				for(dx := 0; dx < u; dx++){
					px := off + c*u + dx;
					o := (r*u + dy) * bpl + px/8;
					buf[o] |= byte (16r80 >> (px & 7));
				}
		}
	}
	m.writepixels(Rect((x0, y0), (x0 + w, y0 + h)), buf);
}

# an icon alone as (ink, mask), for a Tk image
iconimage(d: ref Draw->Display, ic: array of string, u: int): (ref Draw->Image, ref Draw->Image)
{
	r := Rect((0, 0), (iconw(ic) * u, len ic * u));
	m := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	i := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	putimgicon(m, ic, 0, 0, u);
	return (i, m);
}

tzkey := "";

nowclock(): string
{
	# Daytime reads the zone once: load it again when Virgil picked
	# another one (sysinit binds /tmp/timezone over /locale/timezone)
	(ok, d) := sys->stat("/locale/timezone");
	if(ok >= 0){
		k := sys->sprint("%d.%d.%bd", d.qid.vers, d.mtime, d.length);
		if(tzkey != "" && k != tzkey)
			daytime = load Daytime Daytime->PATH;
		tzkey = k;
	}
	if(daytime == nil)
		return "--:--";
	t := daytime->now();
	if(t < ClockMin)
		return "--:--";
	tm := daytime->local(t);
	return sys->sprint("%.2d:%.2d", tm.hour, tm.min);
}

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

# value of "key=" in a key=value text, nil if absent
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

battpoll()
{
	pct := -1;
	chg := 0;
	s := readsmall("/dev/battery");
	if(s != nil){
		v := kv(s, "percent");
		if(v != nil && v != "" && v[0] >= '0' && v[0] <= '9'){
			pct = int v;
			if(pct > 100)
				pct = 100;
			chg = kv(s, "status") == "charging";
		}
	}
	tray.battpct = pct;
	tray.charging = chg;
}

statpoll()
{
	w := -2;
	rssi := 0;
	s := readsmall("/net/ether0/ifstats");
	if(s != nil){
		w = -1;
		link := 0;
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			(nf, f) := sys->tokenize(hd ln, " \t");
			if(nf < 2)
				continue;
			case hd f {
			"link" =>	link = hd tl f == "1";
			"rssi" =>	rssi = int hd tl f;
			}
		}
		if(link){
			w = rssibars(rssi);
			# a bar only moves when the RSSI clears it by RssiHyst dB
			if(tray.wifi > 0 && w != tray.wifi && rssi != 0){
				lo := rssibars(rssi - RssiHyst);
				hi := rssibars(rssi + RssiHyst);
				if(tray.wifi >= lo && tray.wifi <= hi)
					w = tray.wifi;
			}
		}
	}
	tray.wifi = w;

	snd := 0;
	s = readsmall("/dev/buttonsinfo");
	if(s != nil){
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			(nil, f) := sys->tokenize(hd ln, " \t");
			for(; f != nil && tl f != nil; f = tl f)
				if(hd f == "sound"){
					snd = hd tl f != "0";
					break;
				}
		}
	}
	tray.sound = snd;

	cf := 0;
	s = readsmall("/tmp/cftunnel");
	if(s != nil){
		pid := -1;
		nup := 0;
		for(ln := fieldlines(s); ln != nil; ln = tl ln){
			(nf, f) := sys->tokenize(hd ln, " \t");
			if(nf < 2)
				continue;
			case hd f {
			"pid" =>	pid = int hd tl f;
			"up" =>	nup = int hd tl f;
			}
		}
		if(pid > 0 && sys->stat("/prog/" + string pid).t0 >= 0){
			cf = 1;
			if(nup > 0)
				cf = 2;
		}
	}
	tray.cf = cf;
}

sdpoll()
{
	sd := 0;
	s := readsmall("/dev/sd0ctl");
	if(s != nil){
		t := kv(s, "type");
		sd = t != nil && t != "" && t != "none";
	}
	tray.sd = sd;
}

fieldlines(s: string): list of string
{
	(nil, l) := sys->tokenize(s, "\n");
	return l;
}

# Icons: rows of '#' (ink) and '.' (paper), drawn on the 400x240 grid
# and magnified on the 800x480 one.
IcKbd := array[] of {
	"###################",
	"#.................#",
	"#.##.##.##.##.##..#",
	"#.................#",
	"#..##.##.##.##.##.#",
	"#.................#",
	"#.##.#######.##...#",
	"#.................#",
	"###################",
};
# The charger: a bolt, beside the battery gauge while it charges.
IcBolt := array[] of {
	".....##",
	"....##.",
	"...##..",
	"..##...",
	".######",
	"######.",
	"...##..",
	"..##...",
	".##....",
	"##.....",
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

# The WiFi signal: four bars rising left to right, the ones the signal
# reaches filled, the rest hollow (all hollow: no link).
wifiicon(n: int): array of string
{
	heights := array[] of {4, 6, 8, 10};
	H := 10;
	rows := array[H] of string;
	for(y := 0; y < H; y++){
		r := "";
		for(b := 0; b < 4; b++){
			if(b > 0)
				r += ".";
			top := H - heights[b];
			if(y < top)
				r += "...";
			else if(b < n || y == top || y == H-1)
				r += "###";
			else
				r += "#.#";
		}
		rows[y] = r;
	}
	return rows;
}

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
