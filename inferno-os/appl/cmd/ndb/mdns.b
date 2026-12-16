implement Mdns;

#
# Multicast DNS (RFC 6762) and DNS-based service discovery (RFC 6763)
# for Inferno: Stickys and other Inferno hosts find each other on the
# local link without an ndb entry or a registry address.
#
# ndb/mdns is both halves:
#	responder	answers for <sysname>.local, its reverse name and the
#			services published through ctl (_styx._tcp and the like)
#	querier		keeps a cache of what others announce and asks the
#			link on behalf of the files below
#
# Files (union-mounted after the network directory, like cs and dns):
#	/net/mdns/ctl		publish, unpublish, browse, host, debug
#	/net/mdns/query		write "name type", read one answer per read
#				(same protocol as /net/dns; cs uses it for .local)
#	/net/mdns/services	read: services seen on the link
#	/net/mdns/published	read: what this host answers for
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "string.m";
	str: String;
include "ip.m";
	ip: IP;
	IPaddr: import ip;
include "dial.m";
	dial: Dial;
include "styx.m";
	styx: Styx;
	Tmsg, Rmsg: import styx;
include "styxservers.m";
	styxservers: Styxservers;
	Styxserver, Fid, Navigator, Navop: import styxservers;
	Enotdir, Enotfound: import Styxservers;

Mdns: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

Qroot, Qdir, Qctl, Qquery, Qservices, Qpublished: con iota;

Port:		con 5353;
Group:		con "224.0.0.251";
Udphdrlen:	con 52;	# IP->Udphdrlen
Udprport:	con 48;

# resource record types and classes
Ta:	con 1;
Tptr:	con 12;
Ttxt:	con 16;
Taaaa:	con 28;
Tsrv:	con 33;
Tnsec:	con 47;
Tany:	con 255;
Cin:	con 1;
Cflush:	con 16r8000;	# cache-flush bit on records, unicast-response bit on questions

Hostttl:	con 120;	# RFC 6762 §10: records about a host
Svcttl:	con 4500;	# other records
Ncache:	con 256;	# entries kept, oldest dropped first
Tick:	con 250;	# ms
Querytime:	con 1000;	# ms to wait for answers to a query
Hostcheck:	con 2000;	# ms between looks at /net/ipifc

Maxmsg:	con 1500;
Svctype:	con "_services._dns-sd._udp.local";

RR: adt {
	name:	string;
	rtype:	int;
	flush:	int;
	ttl:	int;
	target:	string;	# PTR, SRV
	prio, weight, port:	int;	# SRV
	txt:	list of string;	# TXT
	data:	array of byte;	# A, AAAA and anything else
	expire:	int;	# cache: millisec when it goes
	when:	int;	# cache: millisec when it came

	same:	fn(a: self ref RR, b: ref RR): int;
	text:	fn(r: self ref RR): string;
};

Question: adt {
	name:	string;
	qtype:	int;
	unicast:	int;
};

Msg: adt {
	id:	int;
	flags:	int;
	qd:	list of ref Question;
	an:	list of ref RR;
	rest:	list of ref RR;	# authority and additional
};

Pub: adt {
	inst:	string;	# instance label, may hold spaces and dots
	stype:	string;	# _styx._tcp.local
	port:	int;
	txt:	list of string;
	ready:	int;	# probed and announced
};

Probe: adt {
	pub:	ref Pub;	# nil: the host name
	n:	int;
	next:	int;
};

Pending: adt {
	kind:	int;
	tag:	int;
	fid:	int;
	name:	string;
	qtype:	string;
	deadline:	int;
	stage:	int;
	wm:	ref Tmsg.Write;
	rm:	ref Tmsg.Read;
};
Pquery, Pservices: con iota;

Answers: adt {
	fid:	int;
	lines:	array of string;
	next:	int;
};

Regd: adt {
	key:	string;
	fd:	ref Sys->FD;
	seen:	int;
};

stderr: ref Sys->FD;
debug := 0;
net := "/net";
hostname: string;	# label, without .local
owner := "network";	# of the files
hostready := 0;
myaddrs: list of IPaddr;
pubs: list of ref Pub;
probes: list of ref Probe;
announces: list of (int, ref Pub);	# (when, pub or nil for host records)
cache: list of ref RR;
ncache := 0;
pending: list of ref Pending;
answers: list of ref Answers;
watch: list of string;
registry: string;	# nil, or the registry to keep in step
regd: list of ref Regd;
srv: ref Styxserver;
conn: ref Dial->Connection;
lastcheck := 0;
lastbrowse := 0;
nquery := 0;

init(nil: ref Draw->Context, args: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);
	str = load String String->PATH;
	if(str == nil)
		loaderr(String->PATH);
	ip = load IP IP->PATH;
	if(ip == nil)
		loaderr(IP->PATH);
	ip->init();
	dial = load Dial Dial->PATH;
	if(dial == nil)
		loaderr(Dial->PATH);
	styx = load Styx Styx->PATH;
	if(styx == nil)
		loaderr(Styx->PATH);
	styx->init();
	styxservers = load Styxservers Styxservers->PATH;
	if(styxservers == nil)
		loaderr(Styxservers->PATH);
	styxservers->init(styx);

	arg := load Arg Arg->PATH;
	if(arg == nil)
		loaderr(Arg->PATH);
	arg->init(args);
	arg->setusage("ndb/mdns [-d] [-h host] [-x net] [-r registry] [-b type]... [-p type!port]...");
	toPublish: list of string;
	watch = "_styx._tcp.local" :: nil;
	watchset := 0;
	while((o := arg->opt()) != 0)
		case o {
		'd' =>	debug++;
		'h' =>	hostname = label(arg->earg());
		'x' =>	net = arg->earg();
		'r' =>	registry = arg->earg();
		'b' =>
			if(!watchset)
				watch = nil;
			watchset = 1;
			watch = fqdn(arg->earg()) :: watch;
		'p' =>	toPublish = arg->earg() :: toPublish;
		* =>	arg->usage();
		}
	if(arg->argv() != nil)
		arg->usage();
	arg = nil;

	u := readfile("/dev/user");
	if(u != nil)
		owner = u;
	if(hostname == nil)
		hostname = label(readfile("/dev/sysname"));
	if(hostname == nil)
		hostname = "inferno";

	conn = dial->announce(net+"/udp!*!"+string Port);
	if(conn == nil)
		error(sys->sprint("can't announce udp port %d: %r", Port));
	if(sys->fprint(conn.cfd, "headers") < 0)
		error(sys->sprint("can't set headers mode: %r"));
	sys->fprint(conn.cfd, "ttl 255");
	conn.dfd = sys->open(conn.dir+"/data", Sys->ORDWR);
	if(conn.dfd == nil)
		error(sys->sprint("can't open %s/data: %r", conn.dir));

	for(; toPublish != nil; toPublish = tl toPublish){
		(t, p) := str->splitstrr(hd toPublish, "!");
		if(t == nil || int p <= 0)
			error("bad -p "+hd toPublish+": want type!port");
		e := publish(hostname, t[0:len t-1], int p, nil);
		if(e != nil)
			error(e);
	}

	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		error(sys->sprint("can't make pipe: %r"));
	navops := chan of ref Navop;
	spawn navigator(navops);
	tchan: chan of ref Tmsg;
	(tchan, srv) = Styxserver.new(p[0], Navigator.new(navops), big Qroot);
	sync := chan of int;
	spawn serve(tchan, navops, sync, p[0].fd);
	<-sync;
	if(sys->mount(p[1], nil, net, Sys->MAFTER, nil) < 0)
		error(sys->sprint("can't mount on %s: %r", net));
	p = nil;
}

loaderr(p: string)
{
	error(sys->sprint("can't load %s: %r", p));
}

error(s: string)
{
	sys->fprint(stderr, "mdns: %s\n", s);
	raise "fail:error";
}

dprint(s: string)
{
	if(debug)
		sys->fprint(stderr, "mdns: %s\n", s);
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[128] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

# a host name label: lower case letters, digits and '-'
label(s: string): string
{
	s = str->tolower(s);
	r := "";
	for(i := 0; i < len s; i++){
		c := s[i];
		if(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-')
			r[len r] = c;
		else if(c == '.' || c == '\n' || c == ' ')
			break;
	}
	return r;
}

fqdn(s: string): string
{
	if(len s > 0 && s[len s-1] == '.')
		s = s[0:len s-1];
	if(!suffix(".local", str->tolower(s)) && str->tolower(s) != "local")
		s += ".local";
	return s;
}

suffix(suf, s: string): int
{
	return len s >= len suf && s[len s-len suf:] == suf;
}

nameeq(a, b: string): int
{
	return a == b || str->tolower(a) == str->tolower(b);
}

# instance labels can hold dots: they travel escaped, as in DNS text
esc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++){
		if(s[i] == '.' || s[i] == '\\')
			r[len r] = '\\';
		r[len r] = s[i];
	}
	return r;
}

unesc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++){
		if(s[i] == '\\' && i+1 < len s)
			i++;
		r[len r] = s[i];
	}
	return r;
}

hostfqdn(): string
{
	return hostname+".local";
}

#
# the Styx side
#

serve(tchan: chan of ref Tmsg, navops: chan of ref Navop, sync: chan of int, fd: int)
{
	sys->pctl(Sys->NEWFD|Sys->FORKNS, fd :: 2 :: conn.dfd.fd :: conn.cfd.fd :: nil);
	stderr = sys->fildes(2);
	pkts := chan of (array of byte, int);
	spawn reader(conn.dfd, pkts);
	ticks := chan of int;
	spawn ticker(ticks);
	sync <-= 1;

	hostprobe();
	checkaddrs(sys->millisec());
Serve:
	for(;;) alt {
	gm := <-tchan =>
		if(gm == nil)
			break Serve;
		if(styxmsg(gm) < 0)
			break Serve;
	(b, n) := <-pkts =>
		if(n < 0){
			sys->fprint(stderr, "mdns: udp read: %r\n");
			break Serve;
		}
		packet(b[0:n]);
	<-ticks =>
		tick(sys->millisec());
	}
	goodbyeall();
	navops <-= nil;
	kill(sys->pctl(0, nil), "killgrp");
}

kill(pid: int, how: string)
{
	fd := sys->open("#p/"+string pid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "%s", how);
}

reader(fd: ref Sys->FD, c: chan of (array of byte, int))
{
	for(;;){
		buf := array[Udphdrlen+9000] of byte;
		n := sys->read(fd, buf, len buf);
		c <-= (buf, n);
		if(n < 0)
			return;
	}
}

ticker(c: chan of int)
{
	for(;;){
		sys->sleep(Tick);
		c <-= 1;
	}
}

styxmsg(gm: ref Tmsg): int
{
	err := "";
	pick m := gm {
	Readerror =>
		sys->fprint(stderr, "mdns: styx read error: %s\n", m.error);
		return -1;
	Open =>
		(fid, mode, nil, e) := srv.canopen(m);
		if((err = e) != nil)
			break;
		fid.open(mode, (fid.path, 0, fid.qtype));
		srv.reply(ref Rmsg.Open(m.tag, (fid.path, 0, fid.qtype), 0));
	Read =>
		(fid, e) := srv.canread(m);
		if((err = e) != nil)
			break;
		if(fid.qtype & Sys->QTDIR)
			srv.read(m);
		else
			err = read(m, fid);
	Write =>
		(fid, e) := srv.canwrite(m);
		if((err = e) != nil)
			break;
		err = write(m, fid);
	Clunk =>
		fid := srv.clunk(m);
		if(fid != nil)
			forget(fid.fid);
	Remove =>
		fid := srv.getfid(m.fid);
		if(fid != nil)
			forget(fid.fid);
		srv.default(gm);
	Flush =>
		for(l := pending; l != nil; l = tl l)
			if((hd l).tag == m.oldtag)
				dropreq(hd l);
		srv.default(gm);
	* =>
		srv.default(gm);
	}
	if(err != "")
		srv.reply(ref Rmsg.Error(gm.tag, err));
	return 0;
}

forget(fid: int)
{
	for(l := pending; l != nil; l = tl l)
		if((hd l).fid == fid)
			dropreq(hd l);
	na: list of ref Answers;
	for(al := answers; al != nil; al = tl al)
		if((hd al).fid != fid)
			na = hd al :: na;
	answers = na;
}

dropreq(p: ref Pending)
{
	np: list of ref Pending;
	for(l := pending; l != nil; l = tl l)
		if(hd l != p)
			np = hd l :: np;
	pending = np;
}

findanswers(fid: int): ref Answers
{
	for(l := answers; l != nil; l = tl l)
		if((hd l).fid == fid)
			return hd l;
	a := ref Answers(fid, nil, 0);
	answers = a :: answers;
	return a;
}

read(m: ref Tmsg.Read, fid: ref Fid): string
{
	case int fid.path {
	Qctl =>
		s := sys->sprint("host %s\n", hostfqdn());
		for(l := myaddrs; l != nil; l = tl l)
			s += sys->sprint("addr %s\n", (hd l).text());
		for(w := watch; w != nil; w = tl w)
			s += sys->sprint("browse %s\n", hd w);
		if(registry != nil)
			s += sys->sprint("registry %s\n", registry);
		srv.reply(styxservers->readstr(m, s));
	Qquery =>
		a := findanswers(fid.fid);
		if(m.offset == big 0)
			a.next = 0;
		if(a.next >= len a.lines){
			srv.reply(ref Rmsg.Read(m.tag, nil));
			break;
		}
		d := array of byte a.lines[a.next++];
		if(len d > m.count)
			d = d[0:m.count];
		srv.reply(ref Rmsg.Read(m.tag, d));
	Qservices =>
		if(m.offset == big 0 || fid.data == nil){
			# ask the link and answer once the replies are in
			for(w := watch; w != nil; w = tl w)
				sendquery(hd w, Tptr);
			pending = ref Pending(Pservices, m.tag, fid.fid, nil, nil,
				sys->millisec()+Querytime, 0, nil, m) :: pending;
			break;
		}
		srv.reply(styxservers->readbytes(m, fid.data));
	Qpublished =>
		s := "";
		for(l := ownrecs(1); l != nil; l = tl l)
			s += (hd l).text()+"\n";
		srv.reply(styxservers->readstr(m, s));
	* =>
		return "permission denied";
	}
	return nil;
}

write(m: ref Tmsg.Write, fid: ref Fid): string
{
	case int fid.path {
	Qctl =>
		e := ctl(string m.data);
		if(e != nil)
			return e;
		srv.reply(ref Rmsg.Write(m.tag, len m.data));
	Qquery =>
		(nf, f) := sys->tokenize(string m.data, " \t\n");
		if(nf != 2)
			return "bad query: want name type";
		a := findanswers(fid.fid);
		a.lines = nil;
		a.next = 0;
		name := hd f;
		qtype := hd tl f;
		t := qtypeof(qtype);
		if(t < 0)
			return "unknown query type "+qtype;
		name = fqdn(name);
		if(qtype == "svc"){
			sendquery(name, Tptr);
		}else{
			lines := lookup(name, qtype);
			if(lines != nil){
				a.lines = lines;
				srv.reply(ref Rmsg.Write(m.tag, len m.data));
				break;
			}
			sendquery(name, t);
		}
		pending = ref Pending(Pquery, m.tag, fid.fid, name, qtype,
			sys->millisec()+Querytime, 0, m, nil) :: pending;
	* =>
		return "permission denied";
	}
	return nil;
}

qtypeof(s: string): int
{
	case s {
	"ip" or "a" =>	return Ta;
	"ipv6" or "aaaa" =>	return Taaaa;
	"ptr" =>	return Tptr;
	"srv" =>	return Tsrv;
	"txt" =>	return Ttxt;
	"svc" =>	return Tptr;
	"all" or "any" =>	return Tany;
	}
	return -1;
}

typename(t: int): string
{
	case t {
	Ta =>	return "ip";
	Taaaa =>	return "ipv6";
	Tptr =>	return "ptr";
	Tsrv =>	return "srv";
	Ttxt =>	return "txt";
	Tnsec =>	return "nsec";
	Tany =>	return "all";
	}
	return "type"+string t;
}

ctl(s: string): string
{
	f := str->unquoted(s);
	if(f == nil)
		return "empty request";
	case hd f {
	"publish" =>
		# publish instance type port [txt...]
		if(len f < 4)
			return "usage: publish instance type port [key=value...]";
		port := int hd tl tl tl f;
		if(port <= 0 || port > 65535)
			return "bad port";
		return publish(hd tl f, hd tl tl f, port, tl tl tl tl f);
	"unpublish" =>
		if(len f != 3)
			return "usage: unpublish instance type";
		return unpublish(hd tl f, fqdn(hd tl tl f));
	"browse" =>
		for(f = tl f; f != nil; f = tl f){
			t := fqdn(hd f);
			for(w := watch; w != nil; w = tl w)
				if(nameeq(hd w, t))
					break;
			if(w == nil)
				watch = t :: watch;
			sendquery(t, Tptr);
		}
	"host" =>
		if(len f != 2 || label(hd tl f) == nil)
			return "usage: host name";
		goodbye(nil);
		hostname = label(hd tl f);
		hostprobe();
	"debug" =>
		if(len f > 1)
			debug = int hd tl f;
		else
			debug = !debug;
	* =>
		return "unknown request";
	}
	return nil;
}

publish(inst, stype: string, port: int, txt: list of string): string
{
	stype = fqdn(stype);
	(n, l) := sys->tokenize(stype, ".");
	if(n < 3 || (hd l)[0] != '_' || (hd tl l != "_tcp" && hd tl l != "_udp"))
		return "bad service type "+stype+": want _name._tcp or _name._udp";
	if(inst == nil || len inst > 63)
		return "bad instance name";
	for(pl := pubs; pl != nil; pl = tl pl)
		if(nameeq((hd pl).inst, inst) && nameeq((hd pl).stype, stype)){
			(hd pl).port = port;
			(hd pl).txt = txt;
			if((hd pl).ready)
				announce(hd pl, sys->millisec());
			return nil;
		}
	p := ref Pub(inst, stype, port, txt, 0);
	pubs = p :: pubs;
	probes = ref Probe(p, 0, sys->millisec()) :: probes;
	return nil;
}

unpublish(inst, stype: string): string
{
	np: list of ref Pub;
	found: ref Pub;
	for(pl := pubs; pl != nil; pl = tl pl)
		if(nameeq((hd pl).inst, inst) && nameeq((hd pl).stype, stype))
			found = hd pl;
		else
			np = hd pl :: np;
	if(found == nil)
		return "not published";
	if(found.ready)
		goodbye(found);
	pubs = np;
	nprobes: list of ref Probe;
	for(l := probes; l != nil; l = tl l)
		if((hd l).pub != found)
			nprobes = hd l :: nprobes;
	probes = nprobes;
	return nil;
}

#
# our own records
#

hostrecs(): list of ref RR
{
	rl: list of ref RR;
	for(l := myaddrs; l != nil; l = tl l){
		a := (hd l).v4();
		rl = mkrr(hostfqdn(), Ta, 1, Hostttl) :: rl;
		(hd rl).data = a;
		rev := sys->sprint("%d.%d.%d.%d.in-addr.arpa", int a[3], int a[2], int a[1], int a[0]);
		rl = mkrr(rev, Tptr, 1, Hostttl) :: rl;
		(hd rl).target = hostfqdn();
	}
	return rl;
}

pubrecs(p: ref Pub): list of ref RR
{
	full := esc(p.inst)+"."+p.stype;
	ptr := mkrr(p.stype, Tptr, 0, Svcttl);
	ptr.target = full;
	srvr := mkrr(full, Tsrv, 1, Hostttl);
	srvr.port = p.port;
	srvr.target = hostfqdn();
	txt := mkrr(full, Ttxt, 1, Svcttl);
	txt.txt = p.txt;
	enum := mkrr(Svctype, Tptr, 0, Svcttl);
	enum.target = p.stype;
	return ptr :: srvr :: txt :: enum :: nil;
}

ownrecs(all: int): list of ref RR
{
	rl: list of ref RR;
	if(hostready || all)
		rl = hostrecs();
	for(pl := pubs; pl != nil; pl = tl pl)
		if((hd pl).ready || all)
			rl = append(rl, pubrecs(hd pl));
	return rl;
}

mkrr(name: string, t: int, flush: int, ttl: int): ref RR
{
	return ref RR(name, t, flush, ttl, nil, 0, 0, 0, nil, nil, 0, 0);
}

append(a, b: list of ref RR): list of ref RR
{
	for(; b != nil; b = tl b)
		a = hd b :: a;
	return a;
}

RR.same(a: self ref RR, b: ref RR): int
{
	if(a.rtype != b.rtype || !nameeq(a.name, b.name))
		return 0;
	case a.rtype {
	Tptr =>
		return nameeq(a.target, b.target);
	Tsrv =>
		return a.port == b.port && a.prio == b.prio && a.weight == b.weight && nameeq(a.target, b.target);
	Ttxt =>
		la := a.txt;
		lb := b.txt;
		for(; la != nil && lb != nil; (la, lb) = (tl la, tl lb))
			if(hd la != hd lb)
				return 0;
		return la == nil && lb == nil;
	* =>
		return bytesequal(a.data, b.data);
	}
}

bytesequal(a, b: array of byte): int
{
	if(len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

RR.text(r: self ref RR): string
{
	v: string;
	case r.rtype {
	Ta or Taaaa =>
		if(len r.data == 4)
			v = IPaddr.newv4(r.data).text();
		else if(len r.data == 16)
			v = IPaddr.newv6(r.data).text();
	Tptr =>
		v = str->quoted(r.target :: nil);
	Tsrv =>
		v = sys->sprint("%s!%d", r.target, r.port);
	Ttxt =>
		v = str->quoted(r.txt);
	* =>
		v = sys->sprint("[%d bytes]", len r.data);
	}
	return sys->sprint("%s %s %s", str->quoted(r.name :: nil), typename(r.rtype), v);
}

#
# DNS messages
#

Buf: adt {
	a:	array of byte;
	n:	int;

	put1:	fn(b: self ref Buf, v: int);
	put2:	fn(b: self ref Buf, v: int);
	put4:	fn(b: self ref Buf, v: int);
	putb:	fn(b: self ref Buf, d: array of byte);
	putname:	fn(b: self ref Buf, s: string);
	putrr:	fn(b: self ref Buf, r: ref RR, ttl: int, flush: int);
};

Buf.put1(b: self ref Buf, v: int)
{
	if(b.n >= len b.a){
		na := array[2*len b.a] of byte;
		na[0:] = b.a[0:b.n];
		b.a = na;
	}
	b.a[b.n++] = byte v;
}

Buf.put2(b: self ref Buf, v: int)
{
	b.put1(v>>8);
	b.put1(v);
}

Buf.put4(b: self ref Buf, v: int)
{
	b.put2(v>>16);
	b.put2(v);
}

Buf.putb(b: self ref Buf, d: array of byte)
{
	for(i := 0; i < len d; i++)
		b.put1(int d[i]);
}

# labels split at unescaped dots; no compression on the way out
Buf.putname(b: self ref Buf, s: string)
{
	l := "";
	for(i := 0; i <= len s; i++){
		if(i == len s || s[i] == '.'){
			if(l != nil){
				d := array of byte l;
				if(len d > 63)
					d = d[0:63];
				b.put1(len d);
				b.putb(d);
			}
			l = "";
			continue;
		}
		if(s[i] == '\\' && i+1 < len s)
			i++;
		l[len l] = s[i];
	}
	b.put1(0);
}

Buf.putrr(b: self ref Buf, r: ref RR, ttl: int, flush: int)
{
	b.putname(r.name);
	b.put2(r.rtype);
	c := Cin;
	if(flush && r.flush)
		c |= Cflush;
	b.put2(c);
	b.put4(ttl);
	lo := b.n;
	b.put2(0);
	case r.rtype {
	Tptr =>
		b.putname(r.target);
	Tsrv =>
		b.put2(r.prio);
		b.put2(r.weight);
		b.put2(r.port);
		b.putname(r.target);
	Ttxt =>
		if(r.txt == nil)
			b.put1(0);
		for(l := r.txt; l != nil; l = tl l){
			d := array of byte hd l;
			if(len d > 255)
				d = d[0:255];
			b.put1(len d);
			b.putb(d);
		}
	* =>
		b.putb(r.data);
	}
	rl := b.n - (lo+2);
	b.a[lo] = byte (rl>>8);
	b.a[lo+1] = byte rl;
}

get2(a: array of byte, o: int): int
{
	return (int a[o]<<8) | int a[o+1];
}

get4(a: array of byte, o: int): int
{
	return (get2(a, o)<<16) | get2(a, o+2);
}

getname(a: array of byte, o: int): (string, int)
{
	s := "";
	end := -1;
	for(hops := 0; hops < 32; hops++){
		if(o >= len a)
			return (nil, -1);
		n := int a[o];
		if(n == 0){
			if(end < 0)
				end = o+1;
			return (s, end);
		}
		if((n & 16rC0) == 16rC0){
			if(o+1 >= len a)
				return (nil, -1);
			if(end < 0)
				end = o+2;
			o = ((n & 16r3F)<<8) | int a[o+1];
			continue;
		}
		if(n & 16rC0 || o+1+n > len a)
			return (nil, -1);
		if(s != nil)
			s += ".";
		s += esc(string a[o+1:o+1+n]);
		o += 1+n;
	}
	return (nil, -1);
}

getrr(a: array of byte, o: int): (ref RR, int)
{
	name: string;
	(name, o) = getname(a, o);
	if(o < 0 || o+10 > len a)
		return (nil, -1);
	r := mkrr(name, get2(a, o), (get2(a, o+2) & Cflush) != 0, get4(a, o+4));
	if(r.ttl < 0)
		r.ttl = 0;
	rl := get2(a, o+8);
	o += 10;
	if(o+rl > len a)
		return (nil, -1);
	d := a[o:o+rl];
	case r.rtype {
	Tptr =>
		(r.target, nil) = getname(a, o);
	Tsrv =>
		if(rl < 7)
			return (nil, -1);
		r.prio = get2(d, 0);
		r.weight = get2(d, 2);
		r.port = get2(d, 4);
		(r.target, nil) = getname(a, o+6);
	Ttxt =>
		txt: list of string;
		for(i := 0; i < len d; ){
			n := int d[i++];
			if(i+n > len d)
				break;
			if(n > 0)
				txt = string d[i:i+n] :: txt;
			i += n;
		}
		for(; txt != nil; txt = tl txt)
			r.txt = hd txt :: r.txt;
	* =>
		r.data = array[rl] of byte;
		r.data[0:] = d;
	}
	return (r, o+rl);
}

parsemsg(a: array of byte): ref Msg
{
	if(len a < 12)
		return nil;
	m := ref Msg(get2(a, 0), get2(a, 2), nil, nil, nil);
	qd := get2(a, 4);
	an := get2(a, 6);
	nr := get2(a, 8) + get2(a, 10);
	o := 12;
	for(i := 0; i < qd; i++){
		name: string;
		(name, o) = getname(a, o);
		if(o < 0 || o+4 > len a)
			return nil;
		m.qd = ref Question(name, get2(a, o), (get2(a, o+2) & Cflush) != 0) :: m.qd;
		o += 4;
	}
	for(i = 0; i < an+nr; i++){
		r: ref RR;
		(r, o) = getrr(a, o);
		if(r == nil)
			return nil;
		if(i < an)
			m.an = r :: m.an;
		else
			m.rest = r :: m.rest;
	}
	return m;
}

#
# the wire
#

send(b: ref Buf, dst: array of byte, port: int)
{
	if(b.n > Maxmsg)
		dprint(sys->sprint("message of %d bytes", b.n));
	for(l := myaddrs; l != nil; l = tl l){
		hdr := array[Udphdrlen+b.n] of {* => byte 0};
		hdr[0:] = dst;
		hdr[16:] = (hd l).v6();
		hdr[32:] = (hd l).v6();
		hdr[Udprport] = byte (port>>8);
		hdr[Udprport+1] = byte port;
		hdr[Udprport+2] = byte (Port>>8);
		hdr[Udprport+3] = byte Port;
		hdr[Udphdrlen:] = b.a[0:b.n];
		if(sys->write(conn.dfd, hdr, len hdr) != len hdr)
			dprint(sys->sprint("write: %r"));
		if(dst[12] != byte 224)
			break;	# unicast goes out once
	}
}

groupaddr(): array of byte
{
	(nil, g) := IPaddr.parse(Group);
	return g.v6();
}

newmsg(id, flags, nq, nan, nns, nar: int): ref Buf
{
	b := ref Buf(array[512] of byte, 0);
	b.put2(id);
	b.put2(flags);
	b.put2(nq);
	b.put2(nan);
	b.put2(nns);
	b.put2(nar);
	return b;
}

sendquery(name: string, t: int)
{
	if(myaddrs == nil)
		return;
	b := newmsg(0, 0, 1, 0, 0, 0);
	b.putname(name);
	b.put2(t);
	b.put2(Cin);
	nquery++;
	dprint(sys->sprint("query %s %s", name, typename(t)));
	send(b, groupaddr(), Port);
}

# answers, flags 0x8400: response, authoritative
sendanswers(an, ar: list of ref RR, ttl: int)
{
	if(myaddrs == nil || an == nil)
		return;
	b := newmsg(0, 16r8400, 0, len an, 0, len ar);
	for(; an != nil; an = tl an){
		t := ttl;
		if(t < 0)
			t = (hd an).ttl;
		b.putrr(hd an, t, 1);
	}
	for(; ar != nil; ar = tl ar)
		b.putrr(hd ar, (hd ar).ttl, 1);
	send(b, groupaddr(), Port);
}

packet(a: array of byte)
{
	if(len a < Udphdrlen)
		return;
	src := IPaddr.newv6(a[0:16]);
	sport := get2(a, Udprport);
	m := parsemsg(a[Udphdrlen:]);
	if(m == nil){
		dprint("bad message from "+src.text());
		return;
	}
	for(l := myaddrs; l != nil; l = tl l)
		if((hd l).eq(src))
			return;	# our own, looped back
	if(m.flags & 16r8000){
		response(m);
		return;
	}
	if(m.flags & 16r7800)
		return;	# opcode other than query
	queried(m, a[0:16], sport);
}

# somebody asks: answer for what is ours
queried(m: ref Msg, src: array of byte, sport: int)
{
	own := ownrecs(0);
	an, ar: list of ref RR;
	qd := m.qd;
	for(q := qd; q != nil; q = tl q){
		# another host probing for one of our names: we win only
		# because we were there first (no tie-break)
		for(l := own; l != nil; l = tl l){
			r := hd l;
			if(!nameeq(r.name, (hd q).name))
				continue;
			if((hd q).qtype != Tany && (hd q).qtype != r.rtype)
				continue;
			if(known(m.an, r) || inlist(an, r))
				continue;
			an = r :: an;
		}
	}
	if(an == nil)
		return;
	# additional records (RFC 6763 §12)
	for(l := an; l != nil; l = tl l){
		r := hd l;
		case r.rtype {
		Tptr =>
			for(o := own; o != nil; o = tl o)
				if(nameeq((hd o).name, r.target) && ((hd o).rtype == Tsrv || (hd o).rtype == Ttxt))
					ar = addextra(ar, an, hd o);
			for(o = own; o != nil; o = tl o)
				if((hd o).rtype == Ta && nameeq(r.target, (hd o).name))
					ar = addextra(ar, an, hd o);
		Tsrv =>
			for(o := own; o != nil; o = tl o)
				if((hd o).rtype == Ta && nameeq((hd o).name, r.target))
					ar = addextra(ar, an, hd o);
		}
	}
	for(l = an; l != nil; l = tl l)
		if((hd l).rtype == Tptr)
			for(o := own; o != nil; o = tl o)
				if((hd o).rtype == Ta)
					for(x := own; x != nil; x = tl x)
						if((hd x).rtype == Tsrv && nameeq((hd x).name, (hd l).target))
							ar = addextra(ar, an, hd o);
	dprint(sys->sprint("answer %d+%d records to %s!%d", len an, len ar, IPaddr.newv6(src).text(), sport));
	if(sport != Port){
		# legacy unicast (RFC 6762 §6.7): echo the id and questions, short TTL
		b := newmsg(m.id, 16r8400, len qd, len an, 0, len ar);
		for(q = qd; q != nil; q = tl q){
			b.putname((hd q).name);
			b.put2((hd q).qtype);
			b.put2(Cin);
		}
		for(l = an; l != nil; l = tl l)
			b.putrr(hd l, min((hd l).ttl, 10), 0);
		for(l = ar; l != nil; l = tl l)
			b.putrr(hd l, min((hd l).ttl, 10), 0);
		send(b, src, sport);
		return;
	}
	sendanswers(an, ar, -1);
}

min(a, b: int): int
{
	if(a < b)
		return a;
	return b;
}

addextra(ar, an: list of ref RR, r: ref RR): list of ref RR
{
	if(inlist(ar, r) || inlist(an, r))
		return ar;
	return r :: ar;
}

inlist(l: list of ref RR, r: ref RR): int
{
	for(; l != nil; l = tl l)
		if((hd l).same(r))
			return 1;
	return 0;
}

# known-answer suppression (RFC 6762 §7.1)
known(kl: list of ref RR, r: ref RR): int
{
	for(; kl != nil; kl = tl kl)
		if((hd kl).same(r) && (hd kl).ttl >= r.ttl/2)
			return 1;
	return 0;
}

# somebody answers: keep it, and watch for clashes with our names
response(m: ref Msg)
{
	rl := append(m.an, m.rest);
	now := sys->millisec();
	for(l := rl; l != nil; l = tl l){
		r := hd l;
		conflict(r);
		if(r.rtype == Tnsec)
			continue;
	}
	# cache-flush: a fresh set replaces what was there (RFC 6762 §10.2)
	for(l = rl; l != nil; l = tl l){
		r := hd l;
		if(!r.flush)
			continue;
		nc: list of ref RR;
		for(c := cache; c != nil; c = tl c){
			o := hd c;
			if(o.rtype == r.rtype && nameeq(o.name, r.name) && now - o.when > 1000 && !inlist(rl, o))
				ncache--;
			else
				nc = o :: nc;
		}
		cache = nc;
	}
	for(l = rl; l != nil; l = tl l){
		r := hd l;
		if(r.rtype == Tnsec)
			continue;
		r.when = now;
		if(r.ttl == 0)
			r.expire = now+1000;
		else
			r.expire = now + r.ttl*1000;
		for(c := cache; c != nil; c = tl c)
			if((hd c).same(r))
				break;
		if(c != nil){
			(hd c).ttl = r.ttl;
			(hd c).expire = r.expire;
			(hd c).when = now;
		}else{
			cache = r :: cache;
			ncache++;
		}
	}
	if(ncache > Ncache)
		trimcache();
	completeearly();
}

conflict(r: ref RR)
{
	if(!r.flush || r.rtype == Tnsec)
		return;
	if(nameeq(r.name, hostfqdn()) && (r.rtype == Ta || r.rtype == Taaaa)){
		for(l := hostrecs(); l != nil; l = tl l)
			if((hd l).same(r))
				return;
		sys->fprint(stderr, "mdns: %s is taken by %s\n", hostfqdn(), r.text());
		if(hostready)
			goodbye(nil);
		hostname = rename(hostname);
		hostprobe();
		return;
	}
	for(pl := pubs; pl != nil; pl = tl pl){
		p := hd pl;
		if(r.rtype != Tsrv || !nameeq(r.name, esc(p.inst)+"."+p.stype))
			continue;
		if(nameeq(r.target, hostfqdn()) && r.port == p.port)
			continue;
		sys->fprint(stderr, "mdns: %s.%s is taken\n", p.inst, p.stype);
		if(p.ready)
			goodbye(p);
		p.ready = 0;
		p.inst = rename(p.inst);
		probes = ref Probe(p, 0, sys->millisec()) :: probes;
	}
}

# sticky -> sticky-2 -> sticky-3
rename(s: string): string
{
	for(i := len s-1; i > 0 && s[i] >= '0' && s[i] <= '9'; i--)
		;
	if(i < len s-1 && s[i] == '-')
		return s[0:i+1]+string (int s[i+1:]+1);
	return s+"-2";
}

trimcache()
{
	# drop the entries closest to expiry
	while(ncache > Ncache){
		first: ref RR;
		for(c := cache; c != nil; c = tl c)
			if(first == nil || (hd c).expire < first.expire)
				first = hd c;
		nc: list of ref RR;
		for(c = cache; c != nil; c = tl c)
			if(hd c != first)
				nc = hd c :: nc;
		cache = nc;
		ncache--;
	}
}

expire(now: int)
{
	nc: list of ref RR;
	n := 0;
	for(c := cache; c != nil; c = tl c)
		if((hd c).expire - now > 0){
			nc = hd c :: nc;
			n++;
		}
	cache = nc;
	ncache = n;
}

#
# probing and announcing (RFC 6762 §8)
#

hostprobe()
{
	hostready = 0;
	np: list of ref Probe;
	for(l := probes; l != nil; l = tl l)
		if((hd l).pub != nil)
			np = hd l :: np;
	probes = ref Probe(nil, 0, sys->millisec()) :: np;
	# services point at the host name: announce them again after it
	for(pl := pubs; pl != nil; pl = tl pl)
		(hd pl).ready = 0;
}

probename(p: ref Probe): string
{
	if(p.pub == nil)
		return hostfqdn();
	return esc(p.pub.inst)+"."+p.pub.stype;
}

probetick(now: int)
{
	if(myaddrs == nil)
		return;
	np: list of ref Probe;
	for(l := probes; l != nil; l = tl l){
		p := hd l;
		if(now - p.next < 0){
			np = p :: np;
			continue;
		}
		if(p.pub == nil || hostready){
			if(p.n < 3){
				b := newmsg(0, 0, 1, 0, 0, 0);
				b.putname(probename(p));
				b.put2(Tany);
				b.put2(Cin);
				send(b, groupaddr(), Port);
				p.n++;
				p.next = now + 250;
				np = p :: np;
				continue;
			}
			# nobody objected: it is ours
			if(p.pub == nil){
				hostready = 1;
				sys->fprint(stderr, "mdns: host %s\n", hostfqdn());
				announce(nil, now);
				for(pl := pubs; pl != nil; pl = tl pl){
					x := hd pl;
					found := 0;
					for(o := np; o != nil; o = tl o)
						if((hd o).pub == x)
							found = 1;
					for(o = tl l; o != nil; o = tl o)
						if((hd o).pub == x)
							found = 1;
					if(!found)
						np = ref Probe(x, 3, now) :: np;	# name already probed; only wait for host
				}
			}else{
				p.pub.ready = 1;
				sys->fprint(stderr, "mdns: published %s.%s port %d\n", p.pub.inst, p.pub.stype, p.pub.port);
				announce(p.pub, now);
			}
			continue;
		}
		np = p :: np;
	}
	probes = np;
}

announce(p: ref Pub, now: int)
{
	announces = (now, p) :: (now+1000, p) :: announces;
}

announcetick(now: int)
{
	na: list of (int, ref Pub);
	for(l := announces; l != nil; l = tl l){
		(t, p) := hd l;
		if(now - t < 0){
			na = hd l :: na;
			continue;
		}
		if(p == nil)
			sendanswers(hostrecs(), nil, -1);
		else if(p.ready)
			sendanswers(pubrecs(p), hostrecs(), -1);
	}
	announces = na;
}

goodbye(p: ref Pub)
{
	if(p == nil){
		rl := hostrecs();
		for(pl := pubs; pl != nil; pl = tl pl)
			if((hd pl).ready)
				rl = append(rl, pubrecs(hd pl));
		sendanswers(rl, nil, 0);
	}else
		sendanswers(pubrecs(p), nil, 0);
}

goodbyeall()
{
	if(hostready)
		goodbye(nil);
}

#
# the clock: addresses, probes, announcements, queries, cache, registry
#

tick(now: int)
{
	if(now - lastcheck >= Hostcheck || lastcheck == 0)
		checkaddrs(now);
	probetick(now);
	announcetick(now);
	expire(now);
	pendingtick(now);
	if(registry != nil){
		if(now - lastbrowse > 60*1000 || lastbrowse == 0){
			lastbrowse = now;
			for(w := watch; w != nil; w = tl w)
				sendquery(hd w, Tptr);
		}
		syncregistry();
	}
}

checkaddrs(now: int)
{
	lastcheck = now;
	(ifcs, err) := ip->readipifc(net, -1);
	if(err != nil){
		dprint("readipifc: "+err);
		return;
	}
	nl: list of IPaddr;
	for(; ifcs != nil; ifcs = tl ifcs)
		for(al := (hd ifcs).addrs; al != nil; al = tl al){
			a := (hd al).ip;
			if(!a.isv4() || a.eq(ip->v4noaddr) || int a.v4()[0] == 127)
				continue;
			nl = a :: nl;
		}
	changed := len nl != len myaddrs;
	for(l := nl; l != nil; l = tl l){
		for(o := myaddrs; o != nil; o = tl o)
			if((hd o).eq(hd l))
				break;
		if(o != nil)
			continue;
		changed = 1;
		if(sys->fprint(conn.cfd, "addmulti %s %s", (hd l).text(), Group) < 0)
			sys->fprint(stderr, "mdns: addmulti %s %s: %r\n", (hd l).text(), Group);
		else
			dprint("joined "+Group+" on "+(hd l).text());
	}
	if(!changed)
		return;
	myaddrs = nl;
	if(myaddrs == nil)
		return;
	# new address: say who we are again
	if(hostready)
		hostprobe();
	else{
		for(pl := probes; pl != nil; pl = tl pl)
			if((hd pl).pub == nil)
				break;
		if(pl == nil)
			hostprobe();
	}
	for(w := watch; w != nil; w = tl w)
		sendquery(hd w, Tptr);
}

#
# answers for the query and services files
#

# everything known: the cache plus our own records
known_rrs(): list of ref RR
{
	return append(cache, ownrecs(0));
}

lookup(name, qtype: string): array of string
{
	t := qtypeof(qtype);
	if(qtype == "svc")
		return browse(name);
	lines: list of string;
	for(l := known_rrs(); l != nil; l = tl l){
		r := hd l;
		if(!nameeq(r.name, name) || (t != Tany && r.rtype != t))
			continue;
		s := r.text();
		for(x := lines; x != nil; x = tl x)
			if(hd x == s)
				break;
		if(x == nil)
			lines = s :: lines;
	}
	return l2a(lines);
}

l2a(l: list of string): array of string
{
	a := array[len l] of string;
	for(i := len a-1; i >= 0; i--){
		a[i] = hd l;
		l = tl l;
	}
	return a;
}

Found: adt {
	inst:	string;
	stype:	string;
	host:	string;
	port:	int;
	addr:	string;
	txt:	list of string;
};

# instances of one service type, with their addresses
instances(stype: string, rl: list of ref RR): list of ref Found
{
	fl: list of ref Found;
	for(l := rl; l != nil; l = tl l){
		r := hd l;
		if(r.rtype != Tptr || !nameeq(r.name, stype))
			continue;
		f := ref Found(r.target, stype, nil, 0, nil, nil);
		if(suffix("."+str->tolower(stype), str->tolower(r.target)))
			f.inst = unesc(r.target[0:len r.target-len stype-1]);
		for(s := rl; s != nil; s = tl s){
			x := hd s;
			if(!nameeq(x.name, r.target))
				continue;
			if(x.rtype == Tsrv){
				f.host = x.target;
				f.port = x.port;
			}else if(x.rtype == Ttxt)
				f.txt = x.txt;
		}
		if(f.host != nil)
			for(s = rl; s != nil; s = tl s)
				if((hd s).rtype == Ta && nameeq((hd s).name, f.host)){
					f.addr = IPaddr.newv4((hd s).data).text();
					break;
				}
		dup := 0;
		for(o := fl; o != nil; o = tl o)
			if(nameeq((hd o).inst, f.inst))
				dup = 1;
		if(!dup)
			fl = f :: fl;
	}
	return fl;
}

proto(stype: string): string
{
	(nil, l) := sys->tokenize(stype, ".");
	if(l != nil && tl l != nil && hd tl l == "_udp")
		return "udp";
	return "tcp";
}

dialstr(f: ref Found): string
{
	h := f.addr;
	if(h == nil)
		h = f.host;
	if(h == nil)
		return "-";
	return sys->sprint("%s!%s!%d", proto(f.stype), h, f.port);
}

browse(stype: string): array of string
{
	lines: list of string;
	for(fl := instances(stype, known_rrs()); fl != nil; fl = tl fl)
		lines = sys->sprint("%s svc %s", str->quoted((hd fl).inst :: nil), dialstr(hd fl)) :: lines;
	return l2a(lines);
}

servicestext(): string
{
	s := "";
	rl := known_rrs();
	types := watch;
	# and any other type someone announced
	for(l := rl; l != nil; l = tl l)
		if((hd l).rtype == Tptr && nameeq((hd l).name, Svctype)){
			for(t := types; t != nil; t = tl t)
				if(nameeq(hd t, (hd l).target))
					break;
			if(t == nil)
				types = (hd l).target :: types;
		}
	for(; types != nil; types = tl types)
		for(fl := instances(hd types, rl); fl != nil; fl = tl fl){
			f := hd fl;
			s += sys->sprint("%s %s %s %s", str->quoted(f.inst :: nil), stripLocal(f.stype),
				dialstr(f), f.host);
			if(f.txt != nil)
				s += " "+str->quoted(f.txt);
			s += "\n";
		}
	return s;
}

stripLocal(s: string): string
{
	if(suffix(".local", s))
		return s[0:len s-6];
	return s;
}

# a query is done when its answer is in, or when the time is up
completeearly()
{
	now := sys->millisec();
	for(l := pending; l != nil; l = tl l){
		p := hd l;
		if(p.kind == Pquery && p.qtype != "svc" && p.qtype != "all" && p.qtype != "ptr"
		&& lookup(p.name, p.qtype) != nil)
			finish(p, now);
	}
}

pendingtick(now: int)
{
	for(l := pending; l != nil; l = tl l){
		p := hd l;
		if(now - p.deadline < 0)
			continue;
		if(p.kind == Pquery && p.qtype == "svc" && p.stage == 0){
			# second round: ask for what the first answers left out
			p.stage = 1;
			asked := 0;
			for(fl := instances(p.name, known_rrs()); fl != nil; fl = tl fl){
				f := hd fl;
				if(f.host == nil){
					sendquery(esc(f.inst)+"."+f.stype, Tsrv);
					asked++;
				}else if(f.addr == nil){
					sendquery(f.host, Ta);
					asked++;
				}
			}
			if(asked){
				p.deadline = now + Querytime/2;
				continue;
			}
		}
		finish(p, now);
	}
}

finish(p: ref Pending, nil: int)
{
	dropreq(p);
	case p.kind {
	Pquery =>
		lines := lookup(p.name, p.qtype);
		if(lines == nil){
			srv.reply(ref Rmsg.Error(p.tag, "dns: name does not exist"));
			return;
		}
		a := findanswers(p.fid);
		a.lines = lines;
		a.next = 0;
		srv.reply(ref Rmsg.Write(p.tag, len p.wm.data));
	Pservices =>
		fid := srv.getfid(p.fid);
		d := array of byte servicestext();
		if(fid != nil)
			fid.data = d;
		srv.reply(styxservers->readbytes(p.rm, d));
	}
}

#
# keeping the registry in step: each service found is an entry, gone
# when its records expire (the entry lives as long as our fd on it)
#

syncregistry()
{
	rl := cache;
	for(r := regd; r != nil; r = tl r)
		(hd r).seen = 0;
	for(w := watch; w != nil; w = tl w)
		for(fl := instances(hd w, rl); fl != nil; fl = tl fl){
			f := hd fl;
			if(f.addr == nil)
				continue;
			addr := dialstr(f);
			key := addr+" "+f.inst;
			for(r = regd; r != nil; r = tl r)
				if((hd r).key == key)
					break;
			if(r != nil){
				(hd r).seen = 1;
				continue;
			}
			fd := sys->open(registry+"/new", Sys->OWRITE);
			if(fd == nil){
				dprint(sys->sprint("registry: %r"));
				return;
			}
			s := str->quoted(addr :: "name" :: f.inst :: "mdns" :: stripLocal(f.stype) :: "host" :: f.host :: nil);
			for(t := f.txt; t != nil; t = tl t){
				(k, v) := str->splitstrl(hd t, "=");
				if(v != nil && k != nil && k != "name" && k != "mdns" && k != "host")
					s += " "+str->quoted(k :: v[1:] :: nil);
			}
			if(sys->fprint(fd, "%s", s) < 0){
				dprint(sys->sprint("registry: %s: %r", s));
				continue;
			}
			dprint("registered "+s);
			regd = ref Regd(key, fd, 1) :: regd;
		}
	nr: list of ref Regd;
	for(r = regd; r != nil; r = tl r)
		if((hd r).seen)
			nr = hd r :: nr;
		else
			dprint("unregistered "+(hd r).key);
	regd = nr;
}

#
# the name space
#

navigator(navops: chan of ref Navop)
{
	while((m := <-navops) != nil){
		path := int m.path;
		pick n := m {
		Stat =>
			n.reply <-= dirgen(path);
		Walk =>
			case path {
			Qroot =>
				case n.name {
				".." =>	;
				"mdns" =>	path = Qdir;
				* =>
					n.reply <-= (nil, Enotfound);
					continue;
				}
			Qdir =>
				case n.name {
				".." =>	path = Qroot;
				"ctl" =>	path = Qctl;
				"query" =>	path = Qquery;
				"services" =>	path = Qservices;
				"published" =>	path = Qpublished;
				* =>
					n.reply <-= (nil, Enotfound);
					continue;
				}
			* =>
				n.reply <-= (nil, Enotdir);
				continue;
			}
			n.reply <-= dirgen(path);
		Readdir =>
			d: array of int;
			case path {
			Qroot =>
				d = array[] of {Qdir};
			Qdir =>
				d = array[] of {Qctl, Qquery, Qservices, Qpublished};
			* =>
				n.reply <-= (nil, Enotdir);
				continue;
			}
			for(i := n.offset; i < len d; i++)
				n.reply <-= dirgen(d[i]);
			n.reply <-= (nil, nil);
		}
	}
}

dirgen(path: int): (ref Sys->Dir, string)
{
	name: string;
	perm := 8r666;
	qt := Sys->QTFILE;
	case path {
	Qroot =>
		name = ".";
		perm = Sys->DMDIR|8r555;
		qt = Sys->QTDIR;
	Qdir =>
		name = "mdns";
		perm = Sys->DMDIR|8r555;
		qt = Sys->QTDIR;
	Qctl =>
		name = "ctl";
		perm = 8r644;	# only who started ndb/mdns publishes
	Qquery =>
		name = "query";
	Qservices =>
		name = "services";
		perm = 8r444;
	Qpublished =>
		name = "published";
		perm = 8r444;
	* =>
		return (nil, Enotfound);
	}
	d := ref sys->zerodir;
	d.name = name;
	d.uid = d.gid = owner;
	d.qid.path = big path;
	d.qid.qtype = qt;
	d.mode = perm;
	return (d, nil);
}
