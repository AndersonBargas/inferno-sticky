implement Blefs;

#
# blefs - Bluetooth LE as a file system.
#
# The kernel gives raw HCI (#b/hci, ble/ble.c on the ESP32-S3): one H4
# packet per read and per write.  blefs is the Bluetooth host above it:
# GAP (scan, connect, disconnect), L2CAP for LE, and an ATT/GATT client.
# Every device it connects to becomes a directory, every GATT service a
# directory inside it, every characteristic a directory with its value:
#
#	/n/ble/ctl			scan on|off, connect <addr> [public|random],
#					disconnect <addr>; read: state
#	/n/ble/devices			devices seen while scanning:
#					addr type rssi name
#	/n/ble/<addr>/ctl		read: state; write: disconnect
#	/n/ble/<addr>/<svc>/<chr>/value	read: ATT read; write: ATT write
#	/n/ble/<addr>/<svc>/<chr>/notify	open subscribes (CCCD); each read
#					returns one notification
#	/n/ble/<addr>/<svc>/<chr>/props	properties and handles, as text
#
# UUIDs are the directory names: 4 hex digits for the 16-bit SIG ones
# (180f battery, 2a19 battery level), the full form for 128-bit ones.
#
#	blefs [-D] [-d /dev/hci] [-m /n/ble]
#
# No pairing (SMP answers "not supported"), so characteristics that need
# encryption fail with "insufficient authentication".
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "string.m";
	str: String;
include "styx.m";
	styx: Styx;
	Rmsg, Tmsg: import styx;
include "styxservers.m";
	styxservers: Styxservers;
	Ebadfid, Enotfound, Eopen, Einuse, Eperm: import Styxservers;
	Styxserver, readbytes, readstr, Navigator, Fid: import styxservers;
	nametree: Nametree;
	Tree: import nametree;

Blefs: module {
	init: fn(nil: ref Draw->Context, argv: list of string);
};

# ---- HCI constants ----
H4CMD: con 16r01;
H4ACL: con 16r02;
H4EVT: con 16r04;

OPRESET: con 16r0c03;
OPEVMASK: con 16r0c01;
OPREADADDR: con 16r1009;
OPLEEVMASK: con 16r2001;
OPLEBUFSZ: con 16r2002;
OPLESCANPARAM: con 16r200b;
OPLESCANEN: con 16r200c;
OPLECONN: con 16r200d;
OPLECONNCANCEL: con 16r200e;
OPDISCONN: con 16r0406;

EVDISCONN: con 16r05;
EVCMDDONE: con 16r0e;
EVCMDSTAT: con 16r0f;
EVNUMDONE: con 16r13;
EVLEMETA: con 16r3e;

CIDATT: con 4;
CIDSIG: con 5;
CIDSMP: con 6;

# ATT opcodes
AERR: con 16r01;
AMTUREQ: con 16r02;
AMTURSP: con 16r03;
AFINDINFO: con 16r04;
AFINDINFORSP: con 16r05;
ARDTYPE: con 16r08;
ARDTYPERSP: con 16r09;
AREAD: con 16r0a;
AREADRSP: con 16r0b;
AREADBLOB: con 16r0c;
AREADBLOBRSP: con 16r0d;
ARDGROUP: con 16r10;
ARDGROUPRSP: con 16r11;
AWRITE: con 16r12;
AWRITERSP: con 16r13;
AWRITECMD: con 16r52;
ANOTIFY: con 16r1b;
AINDICATE: con 16r1d;
ACONFIRM: con 16r1e;

MYMTU: con 247;

# characteristic properties
PREAD: con 16r02;
PWRITENR: con 16r04;
PWRITE: con 16r08;
PNOTIFY: con 16r10;
PINDICATE: con 16r20;

# ---- the model ----
Dev: adt {
	addr:	array of byte;	# 6 bytes, HCI order (little-endian)
	atype:	int;		# 0 public, 1 random
	rssi:	int;
	name:	string;
	seen:	int;
};

Chr: adt {
	uuid:	string;
	props:	int;
	decl:	int;		# declaration handle
	vh:	int;		# value handle
	end:	int;		# last handle of the characteristic
	cccd:	int;		# 0 if none
	dir:	big;
	nsub:	int;		# notify fids open
	notes:	list of array of byte;	# queued notifications (newest first)
	nnotes:	int;
	waiting:	list of ref Pend;	# reads blocked on a notification
};

Svc: adt {
	uuid:	string;
	start, end:	int;
	dir:	big;
	chrs:	list of ref Chr;
};

Req: adt {
	kind:	int;
	pdu:	array of byte;
	tag:	int;		# styx tag to answer, -1 if none
	fid:	ref Fid;
	c:	ref Chr;
	s:	ref Svc;
	acc:	array of byte;	# long reads
	cccd:	int;		# value written to a CCCD
};

Rdisc, Rsvc, Rchr, Rdesc, Rread, Rwrite, Rcccd, Rmtu: con iota;

Conn: adt {
	handle:	int;
	addr:	array of byte;
	atype:	int;
	dir:	big;
	ctlq:	big;
	mtu:	int;
	svcs:	list of ref Svc;
	q:	list of ref Req;	# ATT requests, head = in flight
	busy:	int;
	ready:	int;		# discovery finished
	rx:	array of byte;	# L2CAP reassembly
	rxwant:	int;
	nodes:	list of big;	# every path under dir, for removal
};

Pend: adt {
	tag:	int;
	count:	int;
	fid:	int;
};

Node: adt {
	kind:	int;
	conn:	ref Conn;
	c:	ref Chr;
};

Kroot, Kctl, Kdevices, Kconn, Kconnctl, Ksvc, Kchr, Kvalue, Knotify, Kprops: con iota;

stderr: ref Sys->FD;
debug := 0;
hcifd: ref Sys->FD;
tree: ref Tree;
nav: ref Navigator;
srv: ref Styxserver;

Qroot: con big 0;
Qctl: con big 1;
Qdevices: con big 2;
nextq := big 16;
nodes: array of ref Node;	# by path (small paths), grown as needed

localaddr: array of byte;
inited := 0;
initerr: string;
scanning := 0;
scanwant := 0;
connecting: array of byte;
connecttype := 0;
conntag := -1;		# the ctl write waiting for a connection
conncount := 0;
devs: list of ref Dev;
nseen := 0;
conns: list of ref Conn;

ncmd := 1;
cmdq: list of array of byte;	# FIFO (head first)
aclmax := 27;
aclfree := 1;
aclq: list of array of byte;

pktc: chan of array of byte;
readerpid: int;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);
	str = load String String->PATH;
	arg := load Arg Arg->PATH;
	styx = load Styx Styx->PATH;
	styxservers = load Styxservers Styxservers->PATH;
	nametree = load Nametree Nametree->PATH;
	if(str == nil || arg == nil || styx == nil || styxservers == nil || nametree == nil){
		sys->fprint(stderr, "blefs: cannot load modules: %r\n");
		raise "fail:load";
	}
	styx->init();
	styxservers->init(styx);
	nametree->init();

	hci := "/dev/hci";
	mnt := "/n/ble";
	arg->init(argv);
	arg->setusage("blefs [-D] [-d hcifile] [-m mountpoint]");
	while((o := arg->opt()) != 0)
		case o {
		'D' =>	debug++;
		'd' =>	hci = arg->earg();
		'm' =>	mnt = arg->earg();
		* =>	arg->usage();
		}

	# /dev/hci needs the controller on; a simulator path has no ctl
	if(len hci > 4 && hci[len hci - 4:] == "/hci"){
		cfd := sys->open(hci + "ctl", Sys->OWRITE);
		if(cfd != nil && sys->fprint(cfd, "on") < 0)
			sys->fprint(stderr, "blefs: %sctl: %r\n", hci);
		cfd = nil;
	}
	hcifd = sys->open(hci, Sys->ORDWR);
	if(hcifd == nil){
		sys->fprint(stderr, "blefs: open %s: %r\n", hci);
		raise "fail:open";
	}

	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0){
		sys->fprint(stderr, "blefs: pipe: %r\n");
		raise "fail:pipe";
	}
	navop: chan of ref Styxservers->Navop;
	(tree, navop) = nametree->start();
	nav = Navigator.new(navop);
	tchan: chan of ref Tmsg;
	(tchan, srv) = Styxserver.new(fds[0], nav, Qroot);
	nodes = array[64] of ref Node;
	tree.create(Qroot, dir(".", Sys->DMDIR|8r555, Qroot));
	mknode(Qroot, Kroot, nil, nil);
	tree.create(Qroot, dir("ctl", 8r666, Qctl));
	mknode(Qctl, Kctl, nil, nil);
	tree.create(Qroot, dir("devices", 8r444, Qdevices));
	mknode(Qdevices, Kdevices, nil, nil);

	pktc = chan of array of byte;
	pidc := chan of int;
	spawn reader(pidc);
	readerpid = <-pidc;
	hcistart();

	sync := chan of int;
	spawn serve(tchan, sync);
	<-sync;
	if(sys->mount(fds[1], nil, mnt, Sys->MREPL, nil) < 0){
		sys->fprint(stderr, "blefs: mount %s: %r\n", mnt);
		raise "fail:mount";
	}
	fds = nil;
}

reader(pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	buf := array[2048] of byte;
	for(;;){
		n := sys->read(hcifd, buf, len buf);
		if(n <= 0){
			sys->fprint(stderr, "blefs: hci read: %r\n");
			pktc <-= nil;
			return;
		}
		p := array[n] of byte;
		p[0:] = buf[0:n];
		pktc <-= p;
	}
}

serve(tchan: chan of ref Tmsg, sync: chan of int)
{
	sys->pctl(Sys->NEWFD, hcifd.fd :: srv.fd.fd :: 2 :: nil);
	sync <-= 1;
	for(;;) alt {
	gm := <-tchan =>
		if(gm == nil){
			# unmounted: drop the links and the scan (HCI Reset) and
			# let go of the HCI file, so that a later blefs can open it
			sys->write(hcifd, array[] of {byte 16r01, byte 16r03, byte 16r0c, byte 0}, 4);
			kfd := sys->open("/prog/"+string readerpid+"/ctl", Sys->OWRITE);
			if(kfd != nil)
				sys->fprint(kfd, "kill");
			tree.quit();
			exit;
		}
		e := styxmsg(gm);
		if(e != nil)
			srv.reply(ref Rmsg.Error(gm.tag, e));
	p := <-pktc =>
		if(p == nil){
			initerr = "hci closed";
			continue;
		}
		hcipkt(p);
	}
}

# ---- name space ----

Blankdir: Sys->Dir;
dir(name: string, perm: int, q: big): Sys->Dir
{
	d := Blankdir;
	d.name = name;
	d.uid = "ble";
	d.gid = "ble";
	d.qid.path = q;
	if(perm & Sys->DMDIR)
		d.qid.qtype = Sys->QTDIR;
	else
		d.qid.qtype = Sys->QTFILE;
	d.mode = perm;
	return d;
}

mknode(q: big, kind: int, c: ref Conn, ch: ref Chr)
{
	i := int q;
	if(i >= len nodes){
		n := array[2*i] of ref Node;
		n[0:] = nodes;
		nodes = n;
	}
	nodes[i] = ref Node(kind, c, ch);
}

nodeof(q: big): ref Node
{
	i := int q;
	if(i < 0 || i >= len nodes)
		return nil;
	return nodes[i];
}

newq(): big
{
	return nextq++;
}

add(c: ref Conn, parent: big, name: string, perm: int, kind: int, ch: ref Chr): big
{
	q := newq();
	e := tree.create(parent, dir(name, perm, q));
	if(e != nil && e == "file already exists"){
		for(i := 2; e != nil; i++)
			e = tree.create(parent, dir(name + "." + string i, perm, q));
	}
	mknode(q, kind, c, ch);
	if(c != nil)
		c.nodes = q :: c.nodes;
	return q;
}

# ---- styx ----

styxmsg(gm: ref Tmsg): string
{
	pick m := gm {
	Read =>
		(f, err) := srv.canread(m);
		if(f == nil)
			return err;
		if(f.qtype & Sys->QTDIR){
			srv.read(m);
			return nil;
		}
		return fsread(f, m);
	Write =>
		(f, err) := srv.canwrite(m);
		if(f == nil)
			return err;
		return fswrite(f, m);
	Open =>
		f := srv.open(m);
		if(f == nil)
			return nil;
		n := nodeof(f.path);
		if(n != nil && n.kind == Knotify)
			subscribe(n.conn, n.c, 1);
	Clunk =>
		f := srv.getfid(m.fid);
		if(f != nil && f.isopen){
			n := nodeof(f.path);
			if(n != nil && n.kind == Knotify)
				subscribe(n.conn, n.c, -1);
		}
		srv.clunk(m);
	Flush =>
		flush(m.oldtag);
		srv.reply(ref Rmsg.Flush(m.tag));
	* =>
		srv.default(gm);
	}
	return nil;
}

fsread(f: ref Fid, m: ref Tmsg.Read): string
{
	n := nodeof(f.path);
	if(n == nil)
		return Enotfound;
	case n.kind {
	Kctl =>
		srv.reply(readstr(m, ctlstate()));
	Kdevices =>
		if(m.offset == big 0)
			f.data = array of byte devlist();
		srv.reply(readbytes(m, f.data));
	Kconnctl =>
		srv.reply(readstr(m, connstate(n.conn)));
	Kprops =>
		srv.reply(readstr(m, propstr(n.c)));
	Kvalue =>
		if(m.offset > big 0 && f.data != nil){
			srv.reply(readbytes(m, f.data));
			return nil;
		}
		if(!live(n.conn))
			return "disconnected";
		if((n.c.props & PREAD) == 0)
			return "characteristic is not readable";
		attq(n.conn, ref Req(Rread, att2(AREAD, n.c.vh), m.tag, f, n.c, nil, nil, m.count));
	Knotify =>
		if(!live(n.conn))
			return "disconnected";
		if(n.c.notes != nil){
			srv.reply(ref Rmsg.Read(m.tag, popnote(n.c, m.count)));
			return nil;
		}
		n.c.waiting = ref Pend(m.tag, m.count, m.fid) :: n.c.waiting;
	* =>
		return Eperm;
	}
	return nil;
}

fswrite(f: ref Fid, m: ref Tmsg.Write): string
{
	n := nodeof(f.path);
	if(n == nil)
		return Enotfound;
	case n.kind {
	Kctl =>
		return ctlwrite(m);
	Kconnctl =>
		s := trim(string m.data);
		if(s != "disconnect")
			return "usage: disconnect";
		if(live(n.conn))
			hcicmd(OPDISCONN, array[] of {byte n.conn.handle, byte (n.conn.handle>>8), byte 16r13});
		srv.reply(ref Rmsg.Write(m.tag, len m.data));
	Kvalue =>
		if(!live(n.conn))
			return "disconnected";
		c := n.c;
		if(len m.data > n.conn.mtu - 3)
			return sys->sprint("value too long (max %d bytes)", n.conn.mtu - 3);
		if((c.props & PWRITE) != 0){
			attq(n.conn, ref Req(Rwrite, attw(AWRITE, c.vh, m.data), m.tag, f, c, nil, nil, len m.data));
		}else if((c.props & PWRITENR) != 0){
			attsend(n.conn, attw(AWRITECMD, c.vh, m.data));
			srv.reply(ref Rmsg.Write(m.tag, len m.data));
		}else
			return "characteristic is not writable";
	* =>
		return Eperm;
	}
	return nil;
}

flush(tag: int)
{
	for(cl := conns; cl != nil; cl = tl cl){
		c := hd cl;
		for(r := c.q; r != nil; r = tl r)
			if((hd r).tag == tag)
				(hd r).tag = -1;
		for(sl := c.svcs; sl != nil; sl = tl sl)
			for(chl := (hd sl).chrs; chl != nil; chl = tl chl){
				ch := hd chl;
				w: list of ref Pend;
				for(pl := ch.waiting; pl != nil; pl = tl pl)
					if((hd pl).tag != tag)
						w = hd pl :: w;
				ch.waiting = w;
			}
	}
	if(conntag == tag)
		conntag = -1;
}

trim(s: string): string
{
	while(len s > 0 && (s[len s-1] == '\n' || s[len s-1] == ' ' || s[len s-1] == '\r'))
		s = s[0:len s-1];
	return s;
}

ctlwrite(m: ref Tmsg.Write): string
{
	(nil, f) := sys->tokenize(trim(string m.data), " \t");
	if(f == nil)
		return "usage: scan on|off, connect addr [public|random], disconnect addr";
	if(!inited)
		return "controller not ready: " + initerr;
	case hd f {
	"scan" =>
		if(tl f == nil)
			return "usage: scan on|off";
		case hd tl f {
		"on" =>	scan(1);
		"off" =>	scan(0);
		* =>	return "usage: scan on|off";
		}
	"connect" =>
		if(tl f == nil)
			return "usage: connect addr [public|random]";
		a := parseaddr(hd tl f);
		if(a == nil)
			return "bad address";
		if(connof(a) != nil)
			return "already connected";
		if(connecting != nil)
			return "already connecting";
		t := 0;
		d := devof(a);
		if(d != nil)
			t = d.atype;
		if(tl tl f != nil)
			case hd tl tl f {
			"public" =>	t = 0;
			"random" =>	t = 1;
			* =>	return "address type: public or random";
			}
		connecting = a;
		connecttype = t;
		if(scanning)
			scan(0);
		scanwant = 0;
		hcicmd(OPLECONN, array[] of {
			byte 16r60, byte 0, byte 16r30, byte 0,	# scan interval, window
			byte 0,				# no filter list
			byte t,
			a[0], a[1], a[2], a[3], a[4], a[5],
			byte 0,				# own address public
			byte 16r18, byte 0, byte 16r28, byte 0,	# interval 30..50 ms
			byte 0, byte 0,			# latency
			byte 16rf4, byte 16r01,		# supervision 5 s
			byte 0, byte 0, byte 0, byte 0});
		# answered when the connection completes (or fails)
		conntag = m.tag;
		conncount = len m.data;
		return nil;
	"disconnect" =>
		if(tl f == nil)
			return "usage: disconnect addr";
		a := parseaddr(hd tl f);
		c := connof(a);
		if(c == nil){
			if(connecting != nil && a != nil && eqaddr(a, connecting)){
				hcicmd(OPLECONNCANCEL, array[0] of byte);
				srv.reply(ref Rmsg.Write(m.tag, len m.data));
				return nil;
			}
			return "not connected";
		}
		hcicmd(OPDISCONN, array[] of {byte c.handle, byte (c.handle>>8), byte 16r13});
	* =>
		return "unknown command " + hd f;
	}
	srv.reply(ref Rmsg.Write(m.tag, len m.data));
	return nil;
}

ctlstate(): string
{
	s := "";
	if(inited)
		s += "addr " + addrstr(localaddr) + "\n";
	else if(initerr != nil)
		s += "error " + initerr + "\n";
	else
		s += "starting\n";
	if(scanning)
		s += "scan on\n";
	else
		s += "scan off\n";
	if(connecting != nil)
		s += "connecting " + addrstr(connecting) + "\n";
	for(cl := conns; cl != nil; cl = tl cl){
		c := hd cl;
		st := "discovering";
		if(c.ready)
			st = "ready";
		s += sys->sprint("connected %s handle %d mtu %d %s\n", addrstr(c.addr), c.handle, c.mtu, st);
	}
	return s;
}

connstate(c: ref Conn): string
{
	if(!live(c))
		return "disconnected\n";
	st := "discovering";
	if(c.ready)
		st = "ready";
	s := sys->sprint("%s handle %d mtu %d %s\n", addrstr(c.addr), c.handle, c.mtu, st);
	for(sl := c.svcs; sl != nil; sl = tl sl){
		sv := hd sl;
		s += sys->sprint("service %s %d-%d\n", sv.uuid, sv.start, sv.end);
		for(chl := sv.chrs; chl != nil; chl = tl chl)
			s += sys->sprint("\t%s %s\n", (hd chl).uuid, propnames((hd chl).props));
	}
	return s;
}

propnames(p: int): string
{
	s := "";
	if(p & 16r01) s += " broadcast";
	if(p & PREAD) s += " read";
	if(p & PWRITENR) s += " write-without-response";
	if(p & PWRITE) s += " write";
	if(p & PNOTIFY) s += " notify";
	if(p & PINDICATE) s += " indicate";
	if(p & 16r40) s += " signed-write";
	if(len s > 0)
		s = s[1:];
	return s;
}

propstr(c: ref Chr): string
{
	return sys->sprint("%s\nhandle %d value %d cccd %d\n", propnames(c.props), c.decl, c.vh, c.cccd);
}

devlist(): string
{
	s := "";
	for(l := devs; l != nil; l = tl l){
		d := hd l;
		t := "public";
		if(d.atype & 1)
			t = "random";
		name := d.name;
		if(name == nil)
			name = "-";
		s += sys->sprint("%s %s %d %s\n", addrstr(d.addr), t, d.rssi, name);
	}
	return s;
}

# ---- addresses ----

addrstr(a: array of byte): string
{
	if(a == nil)
		return "-";
	return sys->sprint("%.2x:%.2x:%.2x:%.2x:%.2x:%.2x",
		int a[5], int a[4], int a[3], int a[2], int a[1], int a[0]);
}

parseaddr(s: string): array of byte
{
	(n, f) := sys->tokenize(s, ":");
	if(n != 6)
		return nil;
	a := array[6] of byte;
	for(i := 5; i >= 0; i--){
		(v, rest) := str->toint(hd f, 16);
		if(rest != nil || v < 0 || v > 255 || len hd f != 2)
			return nil;
		a[i] = byte v;
		f = tl f;
	}
	return a;
}

eqaddr(a, b: array of byte): int
{
	for(i := 0; i < 6; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

devof(a: array of byte): ref Dev
{
	for(l := devs; l != nil; l = tl l)
		if(eqaddr((hd l).addr, a))
			return hd l;
	return nil;
}

connof(a: array of byte): ref Conn
{
	if(a == nil)
		return nil;
	for(l := conns; l != nil; l = tl l)
		if(eqaddr((hd l).addr, a))
			return hd l;
	return nil;
}

connbyhandle(h: int): ref Conn
{
	for(l := conns; l != nil; l = tl l)
		if((hd l).handle == h)
			return hd l;
	return nil;
}

live(c: ref Conn): int
{
	for(l := conns; l != nil; l = tl l)
		if(hd l == c)
			return 1;
	return 0;
}

# ---- HCI ----

g16(b: array of byte, o: int): int
{
	return int b[o] | (int b[o+1] << 8);
}

hcistart()
{
	hcicmd(OPRESET, array[0] of byte);
	# default events + LE meta (bit 61)
	hcicmd(OPEVMASK, array[] of {byte 16rff, byte 16rff, byte 16rff, byte 16rff,
		byte 16rff, byte 16r1f, byte 0, byte 16r20});
	# LE: connection complete, advertising report, conn update, features, LTK
	hcicmd(OPLEEVMASK, array[] of {byte 16r1f, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0});
	hcicmd(OPREADADDR, array[0] of byte);
	hcicmd(OPLEBUFSZ, array[0] of byte);
}

hcicmd(op: int, p: array of byte)
{
	b := array[4 + len p] of byte;
	b[0] = byte H4CMD;
	b[1] = byte op;
	b[2] = byte (op >> 8);
	b[3] = byte len p;
	b[4:] = p;
	cmdq = append(cmdq, b);
	cmdkick();
}

append(l: list of array of byte, b: array of byte): list of array of byte
{
	r: list of array of byte;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	r = b :: r;
	for(; r != nil; r = tl r)
		l = hd r :: l;
	return l;
}

cmdkick()
{
	while(ncmd > 0 && cmdq != nil){
		b := hd cmdq;
		cmdq = tl cmdq;
		ncmd--;
		hciwrite(b);
	}
}

hciwrite(b: array of byte)
{
	if(debug)
		sys->fprint(stderr, "blefs: > %s\n", hex(b));
	if(sys->write(hcifd, b, len b) != len b)
		sys->fprint(stderr, "blefs: hci write: %r\n");
}

hex(b: array of byte): string
{
	s := "";
	for(i := 0; i < len b && i < 48; i++)
		s += sys->sprint("%.2x", int b[i]);
	return s;
}

hcipkt(p: array of byte)
{
	if(debug)
		sys->fprint(stderr, "blefs: < %s\n", hex(p));
	if(len p < 1)
		return;
	case int p[0] {
	H4EVT =>
		if(len p < 3)
			return;
		event(int p[1], p[3:]);
	H4ACL =>
		if(len p < 5)
			return;
		h := g16(p, 1);
		n := g16(p, 3);
		if(len p < 5 + n)
			return;
		acl(h & 16rfff, (h >> 12) & 3, p[5:5+n]);
	}
}

event(ev: int, p: array of byte)
{
	case ev {
	EVCMDDONE =>
		if(len p < 3)
			return;
		ncmd = int p[0];
		cmddone(g16(p, 1), p[3:]);
		cmdkick();
	EVCMDSTAT =>
		if(len p < 4)
			return;
		ncmd = int p[1];
		st := int p[0];
		op := g16(p, 2);
		if(st != 0 && op == OPLECONN){
			connfail(sys->sprint("connect failed: HCI error %#x", st));
		}else if(st != 0)
			sys->fprint(stderr, "blefs: command %#.4x: status %#x\n", op, st);
		cmdkick();
	EVNUMDONE =>
		if(len p < 1)
			return;
		for(i := 0; i < int p[0] && 1 + 4*i + 4 <= len p; i++)
			aclfree += g16(p, 1 + 4*i + 2);
		aclkick();
	EVDISCONN =>
		if(len p < 4)
			return;
		c := connbyhandle(g16(p, 1));
		if(c != nil)
			dropconn(c, int p[3]);
	EVLEMETA =>
		if(len p < 1)
			return;
		case int p[0] {
		16r01 =>
			connected(p[1:]);
		16r02 =>
			advreport(p[1:]);
		}
	}
}

cmddone(op: int, r: array of byte)
{
	st := 0;
	if(len r > 0)
		st = int r[0];
	case op {
	OPRESET =>
		if(st != 0)
			initerr = sys->sprint("reset failed: %#x", st);
	OPREADADDR =>
		if(st == 0 && len r >= 7){
			localaddr = r[1:7];
		}
	OPLEBUFSZ =>
		if(st == 0 && len r >= 4){
			aclmax = g16(r, 1);
			aclfree = int r[3];
			if(aclmax == 0)
				aclmax = 27;
			if(aclfree == 0)
				aclfree = 1;
		}
		if(initerr == nil)
			inited = 1;
		if(debug)
			sys->fprint(stderr, "blefs: up, %s, acl %d x %d\n", addrstr(localaddr), aclfree, aclmax);
	OPLESCANEN =>
		if(st == 0)
			scanning = scanwant;
	OPLECONNCANCEL =>
		;
	}
	if(st != 0 && op != OPRESET)
		sys->fprint(stderr, "blefs: command %#.4x: status %#x\n", op, st);
}

scan(on: int)
{
	scanwant = on;
	if(on){
		hcicmd(OPLESCANPARAM, array[] of {byte 1,	# active
			byte 16r50, byte 0, byte 16r30, byte 0,	# interval 50 ms, window 30 ms
			byte 0, byte 0});
		hcicmd(OPLESCANEN, array[] of {byte 1, byte 0});
	}else
		hcicmd(OPLESCANEN, array[] of {byte 0, byte 0});
}

nzero := 0;

zeroaddr(a: array of byte): int
{
	for(i := 0; i < len a; i++)
		if(a[i] != byte 0)
			return 0;
	return 1;
}

advreport(p: array of byte)
{
	if(len p < 1)
		return;
	n := int p[0];
	o := 1;
	for(i := 0; i < n; i++){
		if(o + 9 > len p)
			return;
		atype := int p[o+1];
		a := array[6] of byte;
		a[0:] = p[o+2:o+8];
		dl := int p[o+8];
		if(o + 9 + dl + 1 > len p)
			return;
		data := p[o+9:o+9+dl];
		rssi := int p[o+9+dl];
		if(rssi > 127)
			rssi -= 256;
		o += 9 + dl + 1;
		# no device has the address 0: the controller's exchange memory
		# is not where the baseband can write it (os/esp32s3/ble/ble.c)
		if(zeroaddr(a)){
			if(nzero++ == 0)
				sys->fprint(stderr, "blefs: advertising reports with a zero address: the controller is short of internal RAM (hcictl)\n");
			continue;
		}
		d := devof(a);
		if(d == nil){
			d = ref Dev(a, atype, rssi, nil, 0);
			devs = d :: devs;
		}
		d.atype = atype;
		d.rssi = rssi;
		d.seen = ++nseen;
		nm := adname(data);
		if(nm != nil)
			d.name = nm;
	}
}

adname(d: array of byte): string
{
	for(o := 0; o + 1 < len d; ){
		l := int d[o];
		if(l == 0 || o + 1 + l > len d)
			break;
		t := int d[o+1];
		if(t == 16r08 || t == 16r09){
			s := string d[o+2:o+1+l];
			# keep names usable as one field of a line
			r := "";
			for(i := 0; i < len s; i++)
				if(s[i] == ' ' || s[i] == '\t' || s[i] == '\n')
					r[len r] = '_';
				else
					r[len r] = s[i];
			return r;
		}
		o += 1 + l;
	}
	return nil;
}

connfail(e: string)
{
	connecting = nil;
	if(conntag >= 0)
		srv.reply(ref Rmsg.Error(conntag, e));
	conntag = -1;
}

connected(p: array of byte)
{
	if(len p < 18)
		return;
	st := int p[0];
	if(st != 0){
		connfail(sys->sprint("connect failed: HCI error %#x", st));
		return;
	}
	h := g16(p, 1);
	a := array[6] of byte;
	a[0:] = p[5:11];
	c := ref Conn(h, a, int p[4], big 0, big 0, 23, nil, nil, 0, 0, nil, 0, nil);
	conns = c :: conns;
	c.dir = add(nil, Qroot, addrstr(a), Sys->DMDIR|8r555, Kconn, nil);
	mknode(c.dir, Kconn, c, nil);
	c.ctlq = add(c, c.dir, "ctl", 8r666, Kconnctl, nil);
	if(conntag >= 0)
		srv.reply(ref Rmsg.Write(conntag, conncount));
	conntag = -1;
	connecting = nil;
	# MTU first, then discovery
	attq(c, ref Req(Rmtu, array[] of {byte AMTUREQ, byte MYMTU, byte 0}, -1, nil, nil, nil, nil, 0));
	attq(c, ref Req(Rdisc, rdgroup(1, 16rffff), -1, nil, nil, nil, nil, 0));
}

dropconn(c: ref Conn, reason: int)
{
	if(debug)
		sys->fprint(stderr, "blefs: %s disconnected (%#x)\n", addrstr(c.addr), reason);
	l: list of ref Conn;
	for(cl := conns; cl != nil; cl = tl cl)
		if(hd cl != c)
			l = hd cl :: l;
	conns = l;
	for(r := c.q; r != nil; r = tl r)
		if((hd r).tag >= 0)
			srv.reply(ref Rmsg.Error((hd r).tag, "disconnected"));
	c.q = nil;
	for(sl := c.svcs; sl != nil; sl = tl sl)
		for(chl := (hd sl).chrs; chl != nil; chl = tl chl){
			for(pl := (hd chl).waiting; pl != nil; pl = tl pl)
				srv.reply(ref Rmsg.Error((hd pl).tag, "disconnected"));
			(hd chl).waiting = nil;
		}
	# children were created after their parents: removing in the
	# reverse order of creation empties each directory first
	for(nl := c.nodes; nl != nil; nl = tl nl)
		tree.remove(hd nl);
	tree.remove(c.dir);
}

# ---- ACL / L2CAP ----

acl(h, pb: int, d: array of byte)
{
	c := connbyhandle(h);
	if(c == nil)
		return;
	if(pb == 1){			# continuation
		if(c.rx == nil)
			return;
		n := array[len c.rx + len d] of byte;
		n[0:] = c.rx;
		n[len c.rx:] = d;
		c.rx = n;
	}else{
		if(len d < 4)
			return;
		c.rx = d;
		c.rxwant = g16(d, 0) + 4;
	}
	if(len c.rx < c.rxwant)
		return;
	f := c.rx[0:c.rxwant];
	c.rx = nil;
	cid := g16(f, 2);
	pdu := f[4:];
	case cid {
	CIDATT =>
		attin(c, pdu);
	CIDSIG =>
		sigin(c, pdu);
	CIDSMP =>
		# pairing request or security request: not supported
		if(len pdu > 0 && (int pdu[0] == 16r01 || int pdu[0] == 16r0b))
			l2send(c, CIDSMP, array[] of {byte 16r05, byte 16r05});
	}
}

l2send(c: ref Conn, cid: int, pdu: array of byte)
{
	f := array[4 + len pdu] of byte;
	f[0] = byte len pdu;
	f[1] = byte (len pdu >> 8);
	f[2] = byte cid;
	f[3] = byte (cid >> 8);
	f[4:] = pdu;
	# fragments of at most aclmax bytes
	for(o := 0; o < len f; o += aclmax){
		n := len f - o;
		if(n > aclmax)
			n = aclmax;
		pb := 0;
		if(o > 0)
			pb = 1;
		hh := c.handle | (pb << 12);
		b := array[5 + n] of byte;
		b[0] = byte H4ACL;
		b[1] = byte hh;
		b[2] = byte (hh >> 8);
		b[3] = byte n;
		b[4] = byte (n >> 8);
		b[5:] = f[o:o+n];
		aclq = append(aclq, b);
	}
	aclkick();
}

aclkick()
{
	while(aclfree > 0 && aclq != nil){
		b := hd aclq;
		aclq = tl aclq;
		aclfree--;
		hciwrite(b);
	}
}

sigin(c: ref Conn, p: array of byte)
{
	if(len p < 4)
		return;
	code := int p[0];
	id := p[1];
	case code {
	16r12 =>	# connection parameter update request: reject
		l2send(c, CIDSIG, array[] of {byte 16r13, id, byte 2, byte 0, byte 1, byte 0});
	16r13 or 16r01 =>
		;
	* =>
		if((code & 1) == 0)	# requests are even: command reject, not understood
			l2send(c, CIDSIG, array[] of {byte 16r01, id, byte 2, byte 0, byte 0, byte 0});
	}
}

# ---- ATT client ----

att2(op, h: int): array of byte
{
	return array[] of {byte op, byte h, byte (h >> 8)};
}

attw(op, h: int, d: array of byte): array of byte
{
	b := array[3 + len d] of byte;
	b[0] = byte op;
	b[1] = byte h;
	b[2] = byte (h >> 8);
	b[3:] = d;
	return b;
}

rdgroup(s, e: int): array of byte
{
	return array[] of {byte ARDGROUP, byte s, byte (s>>8), byte e, byte (e>>8), byte 0, byte 16r28};
}

rdchr(s, e: int): array of byte
{
	return array[] of {byte ARDTYPE, byte s, byte (s>>8), byte e, byte (e>>8), byte 3, byte 16r28};
}

findinfo(s, e: int): array of byte
{
	return array[] of {byte AFINDINFO, byte s, byte (s>>8), byte e, byte (e>>8)};
}

attsend(c: ref Conn, pdu: array of byte)
{
	l2send(c, CIDATT, pdu);
}

attq(c: ref Conn, r: ref Req)
{
	l: list of ref Req;
	for(q := c.q; q != nil; q = tl q)
		l = hd q :: l;
	l = r :: l;
	c.q = nil;
	for(; l != nil; l = tl l)
		c.q = hd l :: c.q;
	attkick(c);
}

attkick(c: ref Conn)
{
	while(!c.busy && c.q != nil){
		r := hd c.q;
		if(r.pdu == nil){
			# a marker, not a request: the step after everything
			# queued before it has been answered
			c.q = tl c.q;
			case r.kind {
			Rdesc =>	descplan(c);
			Rcccd =>	mkdirs(c);
			}
			continue;
		}
		c.busy = 1;
		attsend(c, r.pdu);
	}
}

# the head request got its answer (or an error): next one
attnext(c: ref Conn)
{
	if(c.q != nil)
		c.q = tl c.q;
	c.busy = 0;
	attkick(c);
}

atterr(e: int): string
{
	case e {
	16r01 =>	return "invalid handle";
	16r02 =>	return "read not permitted";
	16r03 =>	return "write not permitted";
	16r05 =>	return "insufficient authentication (pairing is not supported)";
	16r06 =>	return "request not supported";
	16r07 =>	return "invalid offset";
	16r08 =>	return "insufficient authorization";
	16r0a =>	return "attribute not found";
	16r0d =>	return "invalid attribute value length";
	16r0f =>	return "insufficient encryption (pairing is not supported)";
	}
	return sys->sprint("ATT error %#x", e);
}

attin(c: ref Conn, p: array of byte)
{
	if(len p < 1)
		return;
	op := int p[0];
	case op {
	ANOTIFY or AINDICATE =>
		if(len p >= 3)
			note(c, g16(p, 1), p[3:]);
		if(op == AINDICATE)
			attsend(c, array[] of {byte ACONFIRM});
		return;
	AMTUREQ =>
		attsend(c, array[] of {byte AMTURSP, byte MYMTU, byte 0});
		return;
	}
	if((op & 16r40) != 0)		# a command from the peer: no answer
		return;
	if((op & 1) == 0){		# a request from the peer: we serve no GATT
		h := 0;
		if(len p >= 3)
			h = g16(p, 1);
		attsend(c, array[] of {byte AERR, byte op, byte h, byte (h>>8), byte 16r0a});
		return;
	}
	if(!c.busy || c.q == nil)
		return;
	r := hd c.q;
	if(op == AERR){
		e := 0;
		if(len p >= 5)
			e = int p[4];
		atterror(c, r, e);
		return;
	}
	attrsp(c, r, op, p);
}

atterror(c: ref Conn, r: ref Req, e: int)
{
	case r.kind {
	Rdisc =>
		# end of the services: their characteristics
		svcsorted(c);
		for(sl := c.svcs; sl != nil; sl = tl sl){
			sv := hd sl;
			attq(c, ref Req(Rchr, rdchr(sv.start, sv.end), -1, nil, nil, sv, nil, 0));
		}
		attq(c, ref Req(Rdesc, nil, -1, nil, nil, nil, nil, 0));	# marks the end
	Rchr =>
		;
	Rmtu =>
		;
	Rread =>
		if(r.acc != nil && e == 16r07)	# a blob read past the end
			replyread(r, r.acc);
		else if(r.tag >= 0)
			srv.reply(ref Rmsg.Error(r.tag, atterr(e)));
	Rwrite or Rcccd =>
		if(r.tag >= 0)
			srv.reply(ref Rmsg.Error(r.tag, atterr(e)));
	}
	attnext(c);
}

attrsp(c: ref Conn, r: ref Req, op: int, p: array of byte)
{
	case r.kind {
	Rmtu =>
		if(op == AMTURSP && len p >= 3){
			m := g16(p, 1);
			if(m < MYMTU)
				c.mtu = m;
			else
				c.mtu = MYMTU;
			if(c.mtu < 23)
				c.mtu = 23;
		}
	Rdisc =>
		if(op != ARDGROUPRSP || len p < 2)
			break;
		l := int p[1];
		last := 0;
		for(o := 2; l >= 6 && o + l <= len p; o += l){
			s := g16(p, o);
			e := g16(p, o+2);
			c.svcs = ref Svc(uuidstr(p[o+4:o+l]), s, e, big 0, nil) :: c.svcs;
			last = e;
		}
		if(last != 0 && last < 16rffff){
			# more services: same request from last+1, in place
			r.pdu = rdgroup(last+1, 16rffff);
			c.busy = 0;
			attkick(c);
			return;
		}
		atterror(c, r, 16r0a);
		return;
	Rchr =>
		if(op != ARDTYPERSP || len p < 2)
			break;
		sv := r.s;
		l := int p[1];
		last := 0;
		for(o := 2; l >= 7 && o + l <= len p; o += l){
			h := g16(p, o);
			props := int p[o+2];
			vh := g16(p, o+3);
			sv.chrs = ref Chr(uuidstr(p[o+5:o+l]), props, h, vh, sv.end, 0, big 0, 0, nil, 0, nil) :: sv.chrs;
			last = h;
		}
		if(last != 0 && last < sv.end){
			r.pdu = rdchr(last+1, sv.end);
			c.busy = 0;
			attkick(c);
			return;
		}
	Rdesc =>
		if(op != AFINDINFORSP || len p < 2)
			break;
		fmt := int p[1];
		l := 4;
		if(fmt == 2)
			l = 18;
		last := 0;
		for(o := 2; o + l <= len p; o += l){
			h := g16(p, o);
			if(fmt == 1 && g16(p, o+2) == 16r2902 && r.c.cccd == 0)
				r.c.cccd = h;
			last = h;
		}
		if(r.c.cccd == 0 && last != 0 && last < r.c.end){
			r.pdu = findinfo(last+1, r.c.end);
			c.busy = 0;
			attkick(c);
			return;
		}
	Rread =>
		if(op != AREADRSP && op != AREADBLOBRSP)
			break;
		d := p[1:];
		acc := d;
		if(r.acc != nil){
			acc = array[len r.acc + len d] of byte;
			acc[0:] = r.acc;
			acc[len r.acc:] = d;
		}
		if(len d == c.mtu - 1 && len acc < 512){
			# maybe longer: read blob from where we are
			r.acc = acc;
			r.pdu = array[] of {byte AREADBLOB, byte r.c.vh, byte (r.c.vh>>8), byte len acc, byte (len acc>>8)};
			c.busy = 0;
			attkick(c);
			return;
		}
		replyread(r, acc);
	Rwrite =>
		if(r.tag >= 0)
			srv.reply(ref Rmsg.Write(r.tag, r.cccd));
	Rcccd =>
		;
	}
	attnext(c);
}

replyread(r: ref Req, d: array of byte)
{
	if(r.fid != nil)
		r.fid.data = d;
	if(r.tag < 0)
		return;
	n := r.cccd;		# the read's count
	if(n > len d)
		n = len d;
	srv.reply(ref Rmsg.Read(r.tag, d[0:n]));
}

svcsorted(c: ref Conn)
{
	# the list was built newest first: put it in handle order
	l: list of ref Svc;
	for(sl := c.svcs; sl != nil; sl = tl sl)
		l = hd sl :: l;
	c.svcs = l;
}

# after characteristic discovery: each one's last handle, the CCCD search
# for the ones that notify, and the directories
descplan(c: ref Conn)
{
	for(sl := c.svcs; sl != nil; sl = tl sl){
		sv := hd sl;
		cl: list of ref Chr;
		for(chl := sv.chrs; chl != nil; chl = tl chl)
			cl = hd chl :: cl;
		sv.chrs = cl;		# handle order
		for(chl = sv.chrs; chl != nil; chl = tl chl){
			ch := hd chl;
			if(tl chl != nil)
				ch.end = (hd tl chl).decl - 1;
			else
				ch.end = sv.end;
			if((ch.props & (PNOTIFY|PINDICATE)) != 0 && ch.vh < ch.end)
				attq(c, ref Req(Rdesc, findinfo(ch.vh+1, ch.end), -1, nil, ch, sv, nil, 0));
		}
	}
	attq(c, ref Req(Rcccd, nil, -1, nil, nil, nil, nil, -1));	# then mkdirs
}

mkdirs(c: ref Conn)
{
	for(sl := c.svcs; sl != nil; sl = tl sl){
		sv := hd sl;
		sv.dir = add(c, c.dir, sv.uuid, Sys->DMDIR|8r555, Ksvc, nil);
		for(chl := sv.chrs; chl != nil; chl = tl chl){
			ch := hd chl;
			ch.dir = add(c, sv.dir, ch.uuid, Sys->DMDIR|8r555, Kchr, ch);
			perm := 0;
			if(ch.props & PREAD)
				perm |= 8r444;
			if(ch.props & (PWRITE|PWRITENR))
				perm |= 8r222;
			add(c, ch.dir, "value", perm, Kvalue, ch);
			if(ch.cccd != 0)
				add(c, ch.dir, "notify", 8r444, Knotify, ch);
			add(c, ch.dir, "props", 8r444, Kprops, ch);
		}
	}
	c.ready = 1;
	if(debug)
		sys->fprint(stderr, "blefs: %s ready\n", addrstr(c.addr));
}

subscribe(c: ref Conn, ch: ref Chr, delta: int)
{
	if(!live(c) || ch.cccd == 0)
		return;
	was := ch.nsub;
	ch.nsub += delta;
	v := 0;
	if(was == 0 && ch.nsub > 0){
		if(ch.props & PNOTIFY)
			v = 1;
		else
			v = 2;
	}else if(was > 0 && ch.nsub == 0){
		v = 0;
		ch.notes = nil;
		ch.nnotes = 0;
	}else
		return;
	attq(c, ref Req(Rcccd, attw(AWRITE, ch.cccd, array[] of {byte v, byte 0}), -1, nil, ch, nil, nil, v));
}

note(c: ref Conn, h: int, d: array of byte)
{
	for(sl := c.svcs; sl != nil; sl = tl sl)
		for(chl := (hd sl).chrs; chl != nil; chl = tl chl){
			ch := hd chl;
			if(ch.vh != h)
				continue;
			if(ch.waiting != nil){
				# the oldest waiting read first
				pl := ch.waiting;
				last: ref Pend;
				rest: list of ref Pend;
				for(; pl != nil; pl = tl pl){
					if(last != nil)
						rest = last :: rest;
					last = hd pl;
				}
				w: list of ref Pend;
				for(; rest != nil; rest = tl rest)
					w = hd rest :: w;
				ch.waiting = w;
				n := last.count;
				if(n > len d)
					n = len d;
				srv.reply(ref Rmsg.Read(last.tag, d[0:n]));
				return;
			}
			if(ch.nsub > 0 && ch.nnotes < 32){
				ch.notes = d :: ch.notes;
				ch.nnotes++;
			}
			return;
		}
}

popnote(ch: ref Chr, count: int): array of byte
{
	# oldest = last of the list
	last: array of byte;
	rest: list of array of byte;
	for(l := ch.notes; l != nil; l = tl l){
		if(last != nil)
			rest = last :: rest;
		last = hd l;
	}
	n: list of array of byte;
	for(; rest != nil; rest = tl rest)
		n = hd rest :: n;
	ch.notes = n;
	ch.nnotes--;
	if(count < len last)
		return last[0:count];
	return last;
}

uuidstr(b: array of byte): string
{
	if(len b == 2)
		return sys->sprint("%.4x", g16(b, 0));
	if(len b != 16)
		return hex(b);
	# little-endian on the air; the SIG base folds back to 16 bits
	base := array[] of {byte 16rfb, byte 16r34, byte 16r9b, byte 16r5f, byte 16r80, byte 0,
		byte 0, byte 16r80, byte 0, byte 16r10, byte 0, byte 0};
	sig := 1;
	for(i := 0; i < 12; i++)
		if(b[i] != base[i])
			sig = 0;
	if(sig && b[14] == byte 0 && b[15] == byte 0)
		return sys->sprint("%.4x", g16(b, 12));
	s := "";
	for(i = 15; i >= 0; i--){
		s += sys->sprint("%.2x", int b[i]);
		if(i == 12 || i == 10 || i == 8 || i == 6)
			s += "-";
	}
	return s;
}
