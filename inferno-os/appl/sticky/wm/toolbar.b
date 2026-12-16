implement Toolbar;
include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Screen, Display, Image, Rect, Point, Wmcontext, Pointer: import draw;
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

MAXCONSOLELINES:	con 1024;

# opcoes que o consoleproc consulta (ver init)
showlog:	int;	# -L: nao iconifica a janela do Log (bom para depurar boot)
startsh:	int;	# -S: sobe /dis/wm/sh.dis junto com a barra

# Auto-tail da janela do Log.  conatend = 1: a janela acompanha o fim
# (auto-scroll).  Se o usuario rola para o historico (barra, setas ou
# botoes), vai a 0 e as linhas que chegam so' contam em conpending -- o
# botao "fim (N novas)" aparece e volta ao fim quando tocado.
conatend:	int;
conpending:	int;

# execute this if no menu items have been created
# by the init script.
#
# The stock script ran {autoload=std; load $autoload; pctl newpgrp; wm/sh}&,
# but the Sticky's root has no /dis/sh/std.dis: `load std' failed, the
# background block died before wm/sh, and tapping "shell" did nothing.
# wm/sh already does pctl(NEWPGRP) itself, so plain sh is enough.
# `menu' inserts at the top, so the items read shell, acme, memoria,
# settings.
defaultscript :=
	"{menu settings {wm/settings &}; menu memoria {wm/memory &}; menu acme {acme &}; menu shell {wm/sh &}}";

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

	tbtop = toolbar(ctxt, startmenu, exec, task);
	tkclient->startinput(tbtop, "ptr" :: "control" :: nil);
	layout(tbtop);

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
	# responde depois de drenar o unmap).  O About entra AGORA: antes ele
	# era criado junto com a janela do Log (400x204 em 0,0), que cobria o
	# About por um instante -- um toque no X do About nesse instante era
	# acertado contra a janela do Log (o wm decide pelo framebuffer, e o
	# painel de tinta ainda mostrava o About), entao o X "nao fechava".
	if ((err2 := <-sync) != nil)
		fatal(err2);

	# O About classico do Inferno (wm/about-orig) sobe junto com a barra.
	# Tem de ser **daqui**, depois do consoleproc: o wm entrega o
	# "control" ao primeiro cliente que entra e a toolbar precisa dele
	# para iconificar a janela do console (`task Log`) -- com o About na
	# frente, o `task` cai em "unknown control request" e o console fica
	# mapeado por cima de tudo.  Daqui o About entra como um cliente a
	# mais (o wmlib faz um join novo para cada toplevel, como na janela
	# de console).
	if((about := load Client "/dis/wm/about-orig.dis") != nil)
		spawn about->init(ctxt, "/dis/wm/about-orig.dis" :: nil);
	else
		sys->print("toolbar: cannot load /dis/wm/about-orig.dis: %r\n");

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
#	write("/prog/"+string sys->pctl(0, nil)+"/ctl", "restricted"); # for testing
	for(;;) alt{
	k := <-tbtop.ctxt.kbd =>
		tk->keyboard(tbtop, k);
	m := <-tbtop.ctxt.ptr =>
		tk->pointer(tbtop, *m);
	s := <-tbtop.ctxt.ctl or
	s = <-tbtop.wreq =>
		wmctl(tbtop, s);
	s := <-exec =>
		# guard against parallel access to the shctxt environment
		if (donesetup){
			{
 				shctxt.run(ref Listnode(nil, s) :: nil, 0);
			} exception {
			"fail:*" =>	;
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
		deiconify(hd tl args);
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
	h := 32;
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
		cmd(tbtop, "menubutton .toolbar.start -menu .m -borderwidth 0 -bitmap vitasmall.bit");
		cmd(tbtop, "pack .toolbar.start -side left");
	}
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
	sys->print("toolbar: menu last index=%q\n", tk->cmd(tbtop, ".m index end"));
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
				" -command {send exec " + w + "}");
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
	# Barra de rolagem de 48 px (o default do 4e e' 12): no trilho = 1
	# pagina, nas setas = 1 linha, arrastar = proporcional.  E' o controle
	# de toque que funciona: o clique em botao do Tk nao dispara o invoke
	# neste port e o toque no texto nao chega (ver port-plan §66).
	"scrollbar .cons.scroll -width 48 -command {send scroll t}",
	"text .cons.t -width 43w -height 22w -bg white "+
		"-fg black -font /fonts/misc/latin1.6x13.font "+
		"-yscrollcommand {send scroll s}",
	"pack .cons.scroll -side left -fill y",
	"pack .cons.t -fill both -expand 1",
	# Botoes grandes (filhos diretos de .cons, 30 px de altura, largura
	# toda): "1 pagina acima" e "fim (N novas)".  O clique real funciona
	# (validado no clicktest do §66.7); o toque sintetico de 40 ms em QEMU
	# nao serve de prova porque os pares press/release se atrapalham.
	"button .cons.up -text {^ 1 pagina} -height 30 -command {send scroll p}",
	"pack .cons.up -side bottom -fill x",
	"button .cons.fim -text {fim} -height 30 -command {send scroll e}",
	"pack .cons.fim -side bottom -fill x",
	"pack .cons -expand 1 -fill both",
	"pack propagate . 0",
	# O teclado do wm chega pelo cliente; o Tk entrega as teclas ao widget
	# com "grab" de teclado.  O grab fica no toplevel (e nao no texto)
	# para um caractere digitado nao entrar no log.
	"focus .",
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

	# Rolagem e auto-tail: a barra, as setas e o botao "fim" mandam
	# strings neste canal (o Tk "send" e' bufferizado, nao trava).
	scrollch := chan of string;
	tk->namechan(top, scrollch, "scroll");
	conbindkeys(top);

	# A janela do Log tem de caber no painel: 400x240 com a barra (32 px)
	# embaixo.  Antes ela era dimensionada pelo texto (60w x 15w) e saia
	# 449x194 em x=-49 (metade fora da tela).  Agora e' 400x204 em (0,0):
	# a area visivel acima da barra, ~11 linhas do latin1.6x13.
	cmd(top, ". configure -x " + string top.screenr.min.x +
			" -y " + string top.screenr.min.y +
			" -width " + string (top.screenr.dx() - 2) +
			" -height " + string (top.screenr.dy() - 36));

	# O console do kernel (/dev/log, anel de 16 KB): um thread bloqueia
	# lendo e manda cada pedaco para o laco Tk.  Nada de poll/sleep --
	# Sys->sleep nao volta neste port (sem timer) e a leitura do device
	# dorme no kernel ate' o proximo print.
	conatend = 1;
	logch := chan of string;
	spawn logmon(logch);

	tkclient->startinput(top, "ptr"::"kbd"::nil);
	tkclient->onscreen(top, "onscreen");
	# sem este update o pack fica no tamanho natural (516x133) e a janela
	# de 400x204 so' mostra a parte de cima: o texto e a barra de baixo
	# nao acompanham o tamanho real da janela
	cmd(top, "update");
	if(showlog)
		cmd(top, "update");	# -L: fica visivel desde o boot
	else{
		tkclient->wmctl(top, "task");	# vira o botao "Log" da barra
		# O `. unmap' la' dentro vira um pedido de janela ("delete .")
		# que este laco trataria mais tarde.  Aqui ele e' drenado agora:
		# o About so' pode nascer quando a janela do Log ja' saiu do vidro
		# (ver o comentario no init), e o `-L' nao precisa disso.
		drain(top);
	}
	sync <-= nil;

	for(;;) alt {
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
		sc := <-scrollch =>
			conscroll(top, sc);
		s := <-logch =>
			conouttext(top, s);
	}
}

conout(top: ref Tk->Toplevel, data: array of byte, wc: Sys->Rwrite)
{
	if(wc == nil)
		return;

	s := string data;
	alt{
	wc <-= (len data, nil) =>;
	* =>;
	}
	conouttext(top, s);
}

# Poe texto no widget e rola para o fim.  O tk->quote e' obrigatorio: as
# linhas do kernel trazem chaves, barra invertida e %, que quebram o
# comando do text sem escape (o "'"+s antigo so' funcionava com texto
# simples).
conouttext(top: ref Tk->Toplevel, s: string)
{
	n: int;

	if(len s == 0)
		return;

	tk->cmd(top, ".cons.t insert end " + tk->quote(s));

	n = 0;
	for(i := 0; i < len s; i++)
		if(s[i] == '\n')
			n++;
	nlines += n;
	if(nlines > MAXCONSOLELINES){
		cmd(top, ".cons.t delete 1.0 " + string (nlines/4) + ".0");
		nlines -= nlines / 4;
	}

	if(conatend){
		tk->cmd(top, ".cons.t see end; update");
	}else{
		# o usuario esta' lendo o historico: nao pula para o fim; so'
		# conta as linhas novas e atualiza o botao
		conpending += n;
		conpendingupdate(top);
		tk->cmd(top, "update");
	}
}

# Teclas de rolagem.  As "setas" sao as teclas de view do Inferno
# (module/keyboard.m: Spec|0x10 + 2 = 0xe002 e' Up, 0xe003 Down, 0xe006
# Pgup, 0xe007 Pgdown, 0xe000 Home, 0xe001 End): e' o que o wm entrega ao
# cliente focado quando os botoes (GPIO4/5/6) injetarem setas.  As letras
# u/d/p/n/h/e sao atalhos de uma tecla so' e o caminho de teste pelo
# console -- o console entrega *bytes*, nao runas (ver port-plan §65).
conbindkeys(top: ref Tk->Toplevel)
{
	names := array[] of { "u", "d", "p", "n", "h", "e" };
	codes := array[] of { 16rE002, 16rE003, 16rE006, 16rE007, 16rE000, 16rE001 };

	for(i := 0; i < len names; i++){
		cmd(top, "bind . <Key-" + runestr(codes[i]) +
			"> {send scroll " + names[i] + "}");
		cmd(top, "bind . <Key-" + names[i] + "> {send scroll " + names[i] + "}");
	}
}

# runa -> string UTF-8 (o Tk le a sequencia de tecla como runas)
runestr(c: int): string
{
	buf := array[Sys->UTFmax] of byte;
	n := sys->char2byte(c, buf, 0);
	if(n <= 0)
		return "";
	return string buf[0:n];
}

# 1 se o fim do texto esta' visivel (a janela esta' no fim)
conatendf(top: ref Tk->Toplevel): int
{
	(nil, f) := sys->tokenize(cmd(top, ".cons.t yview"), " ");
	if(f == nil || tl f == nil)
		return 1;
	last := hd tl f;
	return last == "1.0" || last == "1";
}

conpendingupdate(top: ref Tk->Toplevel)
{
	if(conpending > 0){
		cmd(top, ".cons.fim configure -text " +
			tk->quote("fim (" + string conpending + " novas)"));
		sys->print("log: %d linha(s) nova(s) acima\n", conpending);
	}else
		cmd(top, ".cons.fim configure -text {fim}");
}

conscroll(top: ref Tk->Toplevel, c: string)
{
	if(len c < 1)
		return;
	# uma linha por rolagem do usuario no console: e' a prova de que o
	# toque chegou ao cliente (o /dev/log nao ve isto: e' print do Dis)
	if(c[0] != 's')
		sys->print("log: rolagem %q\n", c);
	case c[0] {
	's' =>
		# veio do -yscrollcommand do texto: so' reposiciona o slider
		cmd(top, ".cons.scroll set " + c[1:]);
		return;
	't' =>
		# veio da barra de rolagem (toque): aplica no texto
		cmd(top, ".cons.t yview " + c[1:]);
	'u' =>	cmd(top, ".cons.t yview scroll -1 units");
	'd' =>	cmd(top, ".cons.t yview scroll 1 units");
	'p' =>	cmd(top, ".cons.t yview scroll -1 pages");
	'n' =>	cmd(top, ".cons.t yview scroll 1 pages");
	'h' =>	cmd(top, ".cons.t yview moveto 0.0");
	'e' =>	cmd(top, ".cons.t yview moveto 1.0");
	* =>
		return;
	}
	# Depois de rolar: no fim volta ao auto-tail; no historico o botao
	# "fim" mostra quantas linhas novas chegaram.
	if(conatendf(top)){
		conatend = 1;
		conpending = 0;
		cmd(top, ".cons.t see end");
	}else
		conatend = 0;
	conpendingupdate(top);
	cmd(top, "update");
}

# Leitor do /dev/log.  O device bloqueia quando nao ha' nada novo, entao
# este thread so' acorda quando o kernel imprime.  A leitura comeca no
# byte mais antigo do anel: abrir a janela depois do boot mostra o boot.
logmon(out: chan of string)
{
	fd := sys->open("/dev/log", Sys->OREAD);
	if(fd == nil){
		out <-= sys->sprint("log: /dev/log: %r\n");
		return;
	}
	buf := array[1024] of byte;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0){
			if(n < 0)
				out <-= sys->sprint("log: %r\n");
			break;
		}
		out <-= string buf[0:n];
	}
}
