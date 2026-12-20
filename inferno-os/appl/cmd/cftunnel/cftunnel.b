implement Cftunnel;

# cftunnel: a Cloudflare Tunnel client for Inferno, the part of
# cloudflared that a small machine needs.  It dials the Cloudflare edge,
# registers a connection of a named tunnel (the token from the dashboard
# or `cloudflared tunnel token'), and serves what the edge sends:
#
#	HTTP requests	to an http:// origin, or an answer of its own
#	WebSocket	to a tcp:// or ssh:// origin (cloudflared access tcp/ssh,
#			and the browser-rendered SSH of Cloudflare Access)
#	TCP		(WARP routing) to the address the edge names
#
# Transports: HTTP/2 over TLS (h2.b) and QUIC (quic.b).  See
# docs/cftunnel.md.

include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Display, Image, Rect: import draw;
include "arg.m";
include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;
include "json.m";
	json: JSON;
	JValue: import json;
include "encoding.m";
	base64: Encoding;
include "keyring.m";
	keyring: Keyring;
include "string.m";
	str: String;
include "capnp.m";
	capnp: Capnp;
	Msg, Struct, List, Builder, BStruct: import capnp;
include "cftunnel.m";
include "sh.m";
include "cftls.m";
	cftls: Cftls;

Cftunnel: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

VERSION: con "2026.12.0-inferno";
IFREG: con big 16rf71695ec7fe85497;	# RegistrationServer
IFCFD: con big 16rf548cef9dea2a4a1;	# CloudflaredServer
IFCFG: con big 16rb48edfbdaa25db04;	# ConfigurationManager
IFSESS: con big 16r839445a59fb01686;	# SessionManager
WSGUID: con "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

# the edge: region1.v2.argotunnel.com and region2 (Cloudflare documents
# these ranges for tunnel egress); -e picks another
EDGES := array[] of {
	"198.41.192.7", "198.41.192.27", "198.41.192.47", "198.41.192.57",
	"198.41.192.67", "198.41.192.77", "198.41.192.107", "198.41.192.167",
	"198.41.200.13", "198.41.200.23", "198.41.200.33", "198.41.200.43",
	"198.41.200.53", "198.41.200.63", "198.41.200.113", "198.41.200.193",
};

Rule: adt {
	host:	string;	# nil or "*": any; "*.x": suffix
	path:	string;	# prefix of the path; nil: any
	svc:	string;	# http://h:p, tcp://h:p, ssh://h:p, http_status:N, hello_world
};

stderr: ref Sys->FD;
verbose := 0;
account: string;
tunnelid: array of byte;
secret: array of byte;
clientid: array of byte;
rules: list of ref Rule;
remoterules: list of ref Rule;
connindex := 0;
nconn := 0;	# 0: the default (1 for a quick tunnel, 2 with a token)

# /tmp/cftunnel: what the toolbar's tray shows (appl/sticky/wm/toolbar.b).  Three
# lines, "pid N", "up K" (edge connections registered now) and
# "conns M"; the pid lets a reader tell a stale file from a running
# tunnel.  Rewritten on every registration and drop, removed by fatal.
STATUSFILE: con "/tmp/cftunnel";
statuslock: chan of int;
connup: array of int;
mainpid := 0;
quickurl: string;	# a quick tunnel's address, a fourth line "url ..."

usage()
{
	sys->fprint(stderr, "usage: cftunnel [-v] [-p auto|quic|http2] [-e edge] [-n] [-C cafile] [-c nconn] [-i conn] [-q quickservice] [-P passfile | -w password] [-r host=service]... [-t token|-f tokenfile] [service]\n");
	raise "fail:usage";
}

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);
	arg := load Arg Arg->PATH;
	bufio = load Bufio Bufio->PATH;
	json = load JSON JSON->PATH;
	base64 = load Encoding Encoding->BASE64PATH;
	keyring = load Keyring Keyring->PATH;
	str = load String String->PATH;
	capnp = load Capnp Capnp->PATH;
	if(arg == nil || bufio == nil || json == nil || base64 == nil || keyring == nil || str == nil || capnp == nil)
		fatal(sys->sprint("cannot load a module: %r"));
	json->init(bufio);
	capnp->init();
	shelllock = chan[1] of int;

	proto := "auto";
	edge: string;
	notls := 0;
	token: string;
	cafile: string;
	quicksvc := QUICKSVC;
	arg->init(argv);
	arg->setusage("cftunnel [-v] [-p auto|quic|http2] [-e edge] [-n] [-C cafile] [-c nconn] [-i conn] [-q quickservice] [-P passfile | -w password] [-r host=service]... [-t token|-f tokenfile] [service]");
	while((c := arg->opt()) != 0)
		case c {
		'v' =>	verbose++;
		'p' =>	proto = arg->earg();
		'e' =>	edge = arg->earg();
		'n' =>	notls = 1;	# plain, for a test edge
		'C' =>	cafile = arg->earg();	# other roots, for a test edge
		'i' =>	connindex = int arg->earg();
		'c' =>	nconn = int arg->earg();
		't' =>	token = arg->earg();
		'f' =>	token = readfile(arg->earg());
		'q' =>	quicksvc = arg->earg();	# a test quick-tunnel service
		'P' =>	passfile = arg->earg();	# inferno_shell's password
		'w' =>	password = arg->earg();	# the same, given here (a service's setting)
		'r' =>
			(h, s) := str->splitl(arg->earg(), "=");
			if(s == nil)
				usage();
			rules = ref Rule(h, nil, s[1:]) :: rules;
		* =>	usage();
		}
	argv = arg->argv();
	if(argv != nil)
		rules = ref Rule(nil, nil, hd argv) :: rules;
	rules = rev(rules);
	clientid = randbytes(16);
	mainpid = sys->pctl(0, nil);
	statuslock = chan[1] of int;
	connup = array[4] of {* => 0};
	writestatus();	# running, nothing registered yet (the quick tunnel can take minutes)

	if(proto != "auto" && proto != "http2" && proto != "quic")
		usage();
	if(proto == "quic" && notls)
		fatal("quic needs TLS");
	# auto, as cloudflared: QUIC first; HTTP/2 when QUIC never gets
	# through (UDP blocked on the way)
	auto := proto == "auto";
	if(auto){
		proto = "quic";
		if(notls)
			proto = "http2";
	}
	# installed as a package (apps/cftunnel): the edge's roots are in
	# its folder, which is the current directory
	if(cafile == nil){
		(cok, nil) := sys->stat("/lib/cftunnel/ca.pem");
		(pok, nil) := sys->stat("ca.pem");
		if(cok < 0 && pok >= 0)
			cafile = "ca.pem";
	}
	if(!notls){
		cftls = load Cftls Cftls->PATH;
		if(cftls == nil)
			fatal(sys->sprint("load %s: %r", Cftls->PATH));
		err := cftls->init(cafile);
		if(err != nil)
			fatal(err);
	}

	# no token: a quick tunnel, as `cloudflared tunnel --url': the
	# service hands out a temporary tunnel on a random *.trycloudflare.com
	if(token == nil){
		if(cftls == nil)
			fatal("a quick tunnel needs TLS");
		# the service turns requests away (429) when they come too
		# often: wait and ask again, up to about 5 minutes
		host, qerr: string;
		wait := 10;
		for(try := 0;; try++){
			(host, qerr) = quicktunnel(quicksvc);
			if(qerr == nil || try >= 5)
				break;
			log(sys->sprint("%s; again in %d s", qerr, wait));
			sys->sleep(wait*1000);
			wait *= 2;
		}
		if(qerr != nil)
			fatal(qerr);
		if(rules == nil)
			rules = ref Rule(nil, nil, "hello_world") :: nil;
		sys->fprint(stderr, "cftunnel: your quick tunnel is at https://%s\n", host);
		quickurl = "https://" + host;
		if(nconn == 0)
			nconn = 1;	# as cloudflared: one connection for a quick tunnel
		sys->fprint(stderr, "cftunnel: (it can take a moment to answer; no account, no uptime guarantee, Cloudflare's terms apply)\n");
	}else{
		err := parsetoken(token);
		if(err != nil)
			fatal(err);
		if(nconn == 0)
			nconn = 2;	# one per region
	}
	if(nconn < 1 || connindex < 0 || connindex + nconn > 4)
		fatal("connections: -i and -c must stay within 0 to 3");
	writestatus();

	# HA: nconn connections from index connindex up, each in a loop of
	# its own, alternating between the two regions
	for(k := 1; k < nconn; k++)
		spawn connloop(connindex + k, proto, auto, edge, notls, cafile);
	connloop(connindex, proto, auto, edge, notls, cafile);
}

# connect, serve until the connection drops, then again, with back-off;
# the edge list of the connection's region is walked in turn
connloop(idx: int, proto: string, auto: int, edge: string, notls: int, cafile: string)
{
	backoff := 1;
	attempt := 0;
	quicfails := 0;
	for(e := 0;; e++){
		addr := edge;
		if(addr == nil){
			# region1 is the first half of EDGES, region2 the second
			h := len EDGES / 2;
			addr = EDGES[(idx % 2)*h + (e + idx/2*3) % h];
		}
		if(str->in('!', addr) == 0)
			addr = "tcp!" + addr + "!7844";
		if(proto == "quic" && str->prefix("tcp!", addr))
			addr = "udp" + addr[3:];
		log(sys->sprint("connection %d: connecting to %s (%s)", idx, addr, proto));
		(ok, why) := serve(proto, addr, notls, idx, attempt, cafile);
		connstate(idx, 0);
		if(ok){
			backoff = 1;
			quicfails = 0;
		}
		log(sys->sprint("connection %d ended: %s", idx, why));
		if(auto && proto == "quic" && !ok && ++quicfails >= 3){
			log(sys->sprint("connection %d: quic does not get through: falling back to http2", idx));
			proto = "http2";
		}
		attempt++;
		if(attempt > 255)
			attempt = 255;
		sys->sleep(backoff*1000);
		backoff *= 2;
		if(backoff > 64)
			backoff = 64;
	}
}

rev[T](l: list of T): list of T
{
	r: list of T;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

revh(l: list of Hdr): list of Hdr
{
	r: list of Hdr;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

fatal(s: string)
{
	sys->fprint(stderr, "cftunnel: %s\n", s);
	if(mainpid != 0)
		sys->remove(STATUSFILE);
	raise "fail:error";
}

connstate(idx, on: int)
{
	if(idx < 0 || idx >= len connup || connup[idx] == on)
		return;
	statuslock <-= 1;
	connup[idx] = on;
	writestatus1();
	<-statuslock;
}

writestatus()
{
	statuslock <-= 1;
	writestatus1();
	<-statuslock;
}

# best effort: no /tmp only means the ruler shows no cloud
writestatus1()
{
	n := 0;
	for(i := 0; i < len connup; i++)
		n += connup[i];
	fd := sys->create(STATUSFILE, Sys->OWRITE, 8r644);
	if(fd != nil)
		sys->fprint(fd, "pid %d\nup %d\nconns %d\n", mainpid, n, nconn);
	if(fd != nil && quickurl != nil)
		sys->fprint(fd, "url %s\n", quickurl);
}

log(s: string)
{
	sys->fprint(stderr, "cftunnel: %s\n", s);
}

dbg(s: string)
{
	if(verbose)
		sys->fprint(stderr, "cftunnel: %s\n", s);
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		fatal(sys->sprint("%s: %r", f));
	b := array[8192] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		fatal(sys->sprint("%s: empty", f));
	(nil, l) := sys->tokenize(string b[0:n], " \t\r\n");
	if(l == nil)
		fatal(sys->sprint("%s: empty", f));
	return hd l;
}

randbytes(n: int): array of byte
{
	b := array[n] of byte;
	fd := sys->open("/dev/random", Sys->OREAD);
	if(fd == nil || sys->read(fd, b, n) != n)
		fatal(sys->sprint("/dev/random: %r"));
	return b;
}

# The quick-tunnel service (api.trycloudflare.com): POST /tunnel gives
# {"success": true, "result": {"id", "hostname", "account_tag",
# "secret" (base64)}}, the same credentials a token carries.
QUICKSVC: con "tcp!api.trycloudflare.com!443";
QUICKHOST: con "api.trycloudflare.com";

quicktunnel(svc: string): (string, string)
{
	log("requesting a quick tunnel from " + QUICKHOST);
	(ok, c) := sys->dial(svc, nil);
	if(ok < 0)
		return (nil, sys->sprint("dial %s: %r (for names, run ndb/cs and ndb/dns first)", svc));
	(fd, err) := cftls->client(c.dfd, QUICKHOST, nil);
	if(fd == nil)
		return (nil, "quick tunnel: tls: " + err);
	req := "POST /tunnel HTTP/1.1\r\n" +
		"Host: " + QUICKHOST + "\r\n" +
		"User-Agent: cloudflared/" + VERSION + "\r\n" +
		"Content-Type: application/json\r\n" +
		"Content-Length: 0\r\n" +
		"Connection: close\r\n\r\n";
	b := array of byte req;
	if(sys->write(fd, b, len b) != len b)
		return (nil, sys->sprint("quick tunnel: write: %r"));
	# the whole answer, up to the close
	resp := array[0] of byte;
	buf := array[8192] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0){
		if(len resp + n > 1024*1024)
			return (nil, "quick tunnel: answer too long");
		nr := array[len resp + n] of byte;
		nr[0:] = resp;
		nr[len resp:] = buf[0:n];
		resp = nr;
	}
	(status, body, herr) := httpresp(resp);
	if(herr != nil)
		return (nil, "quick tunnel: " + herr);
	(jv, jerr) := json->readjson(bufio->aopen(body));
	if(jv == nil)
		return (nil, sys->sprint("quick tunnel: status %d: %s", status, jerr));
	if(status < 200 || status > 299 || jv.get("success") == nil || !jv.get("success").istrue())
		return (nil, sys->sprint("quick tunnel: status %d: %s", status, jv.text()));
	r := jv.get("result");
	if(r == nil)
		return (nil, "quick tunnel: no result");
	id := r.get("id");
	h := r.get("hostname");
	a := r.get("account_tag");
	sc := r.get("secret");
	if(id == nil || h == nil || a == nil || sc == nil || !id.isstring() || !h.isstring() || !a.isstring() || !sc.isstring())
		return (nil, "quick tunnel: incomplete result: " + r.text());
	account = jstr(a);
	tunnelid = parseuuid(jstr(id));
	secret = base64->dec(jstr(sc));
	if(tunnelid == nil || secret == nil)
		return (nil, "quick tunnel: bad id or secret");
	return (jstr(h), nil);
}

# an HTTP/1.1 response: status, body (Content-Length, chunked or to the end)
httpresp(a: array of byte): (int, array of byte, string)
{
	e := -1;
	for(i := 0; i + 3 < len a; i++)
		if(a[i] == byte '\r' && a[i+1] == byte '\n' && a[i+2] == byte '\r' && a[i+3] == byte '\n'){
			e = i;
			break;
		}
	if(e < 0)
		return (0, nil, "no HTTP answer");
	(nil, lines) := sys->tokenize(string a[0:e], "\r\n");
	if(lines == nil)
		return (0, nil, "no HTTP answer");
	(nil, f) := sys->tokenize(hd lines, " ");
	if(len f < 2 || !str->prefix("HTTP/", hd f))
		return (0, nil, "bad status line: " + hd lines);
	status := int hd tl f;
	body := a[e+4:];
	chunked := 0;
	clen := -1;
	for(l := tl lines; l != nil; l = tl l){
		(k, v) := str->splitl(hd l, ":");
		if(v == nil)
			continue;
		v = str->drop(v[1:], " \t");
		case str->tolower(k) {
		"transfer-encoding" =>
			if(str->tolower(v) == "chunked")
				chunked = 1;
		"content-length" =>
			clen = int v;
		}
	}
	if(chunked){
		out := array[0] of byte;
		o := 0;
		for(;;){
			s := o;
			while(o + 1 < len body && !(body[o] == byte '\r' && body[o+1] == byte '\n'))
				o++;
			if(o + 1 >= len body)
				return (0, nil, "short chunked body");
			(sz, nil) := str->toint(string body[s:o], 16);
			o += 2;
			if(sz <= 0)
				break;
			if(o + sz > len body)
				return (0, nil, "short chunk");
			no := array[len out + sz] of byte;
			no[0:] = out;
			no[len out:] = body[o:o+sz];
			out = no;
			o += sz + 2;
		}
		body = out;
	}else if(clen >= 0 && clen < len body)
		body = body[0:clen];
	return (status, body, nil);
}

# The token: base64 of {"a": account tag, "t": tunnel id, "s": secret
# (base64)}.
parsetoken(tok: string): string
{
	b := base64->dec(tok);
	if(b == nil)
		return "token: not base64";
	(jv, err) := json->readjson(bufio->aopen(b));
	if(jv == nil)
		return "token: " + err;
	a := jv.get("a");
	t := jv.get("t");
	s := jv.get("s");
	if(a == nil || t == nil || s == nil || !a.isstring() || !t.isstring() || !s.isstring())
		return "token: missing a, t or s";
	account = jstr(a);
	tunnelid = parseuuid(jstr(t));
	if(tunnelid == nil)
		return "token: bad tunnel id";
	secret = base64->dec(jstr(s));
	if(secret == nil)
		return "token: bad secret";
	return nil;
}

jstr(v: ref JValue): string
{
	pick s := v {
	String =>
		return s.s;
	}
	return nil;
}

parseuuid(s: string): array of byte
{
	h := "";
	for(i := 0; i < len s; i++)
		if(s[i] != '-')
			h[len h] = s[i];
	if(len h != 32)
		return nil;
	b := array[16] of byte;
	for(i = 0; i < 16; i++){
		(v, r) := str->toint(h[2*i:2*i+2], 16);
		if(r != nil)
			return nil;
		b[i] = byte v;
	}
	return b;
}

fmtuuid(b: array of byte): string
{
	if(len b != 16)
		return "?";
	s := "";
	for(i := 0; i < 16; i++){
		if(i == 4 || i == 6 || i == 8 || i == 10)
			s += "-";
		s += sys->sprint("%02x", int b[i]);
	}
	return s;
}

#
# one connection to the edge
#

serve(proto, addr: string, notls, idx, attempt: int, cafile: string): (int, string)
{
	(ok, c) := sys->dial(addr, nil);
	if(ok < 0)
		return (0, sys->sprint("dial %s: %r", addr));
	dbg("dialed " + addr);
	fd := c.dfd;
	tr: Transport;
	if(proto == "quic"){
		tr = load Transport QUICPATH;
		if(tr == nil)
			return (0, sys->sprint("load %s: %r", QUICPATH));
	}else{
		if(!notls){
			err: string;
			(fd, err) = cftls->client(fd, "h2.cftunnel.com", nil);
			if(fd == nil)
				return (0, "tls: " + err);
		}
		tr = load Transport H2PATH;
		if(tr == nil)
			return (0, sys->sprint("load %s: %r", H2PATH));
	}
	incoming := chan of ref Tstream;
	opt: list of string;
	if(notls)
		opt = "notls" :: opt;
	if(cafile != nil)
		opt = ("ca=" + cafile) :: opt;
	if(verbose > 1)
		opt = "debug" :: opt;
	(ctl, err) := tr->start(fd, addr, incoming, opt);
	if(ctl == nil)
		return (0, err);
	done := chan of string;
	reg := chan of string;
	spawn control(ctl, proto, idx, attempt, reg, done);
	r := <-reg;
	if(r != nil){
		tr->stop();
		return (0, r);
	}
	connstate(idx, 1);
	for(;;) alt {
	t := <-incoming =>
		if(t == nil){
			tr->stop();
			return (1, "the edge closed the connection");
		}
		spawn stream(t, proto);
	why := <-done =>
		tr->stop();
		return (1, why);
	}
}

#
# the control stream: Cap'n Proto RPC.  We call
# RegistrationServer.registerConnection on the edge's bootstrap
# capability, then answer what the edge asks of us (configuration
# updates; anything else is unimplemented).
#

Rpc: adt {
	t:	ref Tstream;
	buf:	array of byte;
	nbuf:	int;

	read:	fn(r: self ref Rpc): (ref Msg, string);
	send:	fn(r: self ref Rpc, b: ref Builder);
};

Rpc.read(r: self ref Rpc): (ref Msg, string)
{
	for(;;){
		(m, n, err) := capnp->parse(r.buf[0:r.nbuf]);
		if(err != nil)
			return (nil, err);
		if(m != nil){
			r.buf[0:] = r.buf[n:r.nbuf];
			r.nbuf -= n;
			return (m, nil);
		}
		a := <-r.t.rd;
		if(a == nil)
			return (nil, "control stream closed");
		if(r.nbuf + len a > len r.buf){
			nb := array[2*(r.nbuf + len a)] of byte;
			nb[0:] = r.buf[0:r.nbuf];
			r.buf = nb;
		}
		r.buf[r.nbuf:] = a;
		r.nbuf += len a;
	}
}

Rpc.send(r: self ref Rpc, b: ref Builder)
{
	r.t.wr <-= b.bytes();
}

# a Message with its union set; returns the body's builder
newmsg(which, dw, np: int): (ref Builder, ref BStruct)
{
	b := Builder.new();
	m := b.root(1, 1);
	m.setu16(0, which);
	return (b, m.newstruct(0, dw, np));
}

Mcall: con 2;
Mreturn: con 3;
Mfinish: con 4;
Mrelease: con 6;
Mbootstrap: con 8;
Mabort: con 1;
Munimplemented: con 0;

control(t: ref Tstream, proto: string, idx, attempt: int, reg, done: chan of string)
{
	if(t.resp != nil)
		t.resp <-= (":status", "200") :: nil;
	r := ref Rpc(t, array[4096] of byte, 0);

	# question 0: bootstrap
	(b, bs) := newmsg(Mbootstrap, 1, 1);
	bs.setu32(0, 0);
	r.send(b);
	cap := -1;
	registered := 0;
	for(;;){
		(m, err) := r.read();
		if(m == nil){
			if(!registered)
				reg <-= "registration: " + err;
			else
				done <-= err;
			return;
		}
		(root, rerr) := m.root();
		if(root == nil){
			dbg("rpc: " + rerr);
			continue;
		}
		body := root.ptr(0);
		case root.u16(0) {
		Mreturn =>
			if(body == nil)
				continue;
			id := body.u32(0);
			which := body.u16(6);
			p := body.ptr(0);
			if(which == 1){	# exception
				why := "?";
				if(p != nil)
					why = p.text(0);
				if(!registered){
					reg <-= "registration: edge exception: " + why;
					return;
				}
				log("rpc exception: " + why);
				continue;
			}
			if(which != 0 || p == nil)
				continue;
			if(id == 0){
				cap = importedcap(p);
				finish(r, 0);
				if(cap < 0){
					reg <-= "registration: no bootstrap capability";
					return;
				}
				register(r, cap, idx, attempt);
			}else if(id == 1){
				finish(r, 1);
				err = registered1(p, proto, idx);
				if(err != nil){
					reg <-= err;
					return;
				}
				registered = 1;
				reg <-= nil;
			}
		Mbootstrap =>
			if(body != nil)
				rpcexception(r, body.u32(0), "cftunnel exports no bootstrap capability", 3);
		Mcall =>
			if(body != nil)
				call(r, body);
		Mabort =>
			why := "?";
			if(body != nil)
				why = body.text(0);
			if(!registered)
				reg <-= "registration aborted: " + why;
			else
				done <-= "edge aborted the RPC: " + why;
			return;
		Munimplemented =>
			dbg("rpc: the edge did not understand a message");
		* =>
			;	# finish, release, resolve, disembargo
		}
	}
}

# the capability index of the results' content, from the cap table
importedcap(p: ref Struct): int
{
	i := p.cap(0);
	if(i < 0)
		return -1;
	ct := p.lst(1);
	if(ct == nil)
		return -1;
	d := ct.elem(i);
	if(d == nil)
		return -1;
	case d.u16(0) {
	1 or 2 =>	# senderHosted, senderPromise
		return d.u32(4);
	}
	return -1;
}

finish(r: ref Rpc, q: int)
{
	(b, f) := newmsg(Mfinish, 1, 0);
	f.setu32(0, q);
	f.setbit(32, 1);	# releaseResultCaps = false (the field's default is true)
	r.send(b);
}

register(r: ref Rpc, cap, idx, attempt: int)
{
	(b, c) := newmsg(Mcall, 3, 3);
	c.setu32(0, 1);		# questionId
	c.setu16(4, 0);		# registerConnection
	c.setu64(8, IFREG);
	tg := c.newstruct(0, 1, 1);
	tg.setu32(0, cap);
	tg.setu16(4, 0);	# importedCap
	pl := c.newstruct(1, 0, 2);
	pa := pl.newstruct(0, 1, 3);
	au := pa.newstruct(0, 0, 2);
	au.settext(0, account);
	au.setdata(1, secret);
	pa.setdata(1, tunnelid);
	pa.setu8(0, idx);
	op := pa.newstruct(2, 1, 2);
	ci := op.newstruct(0, 0, 4);
	ci.setdata(0, clientid);
	ci.settextlist(1, nil);
	ci.settext(2, VERSION);
	ci.settext(3, "inferno_xtensa");
	op.setu8(2, attempt);
	pl.newlist(1, 0, 1, 1);	# empty cap table
	r.send(b);
}

registered1(p: ref Struct, proto: string, idx: int): string
{
	res := p.ptr(0);
	if(res != nil)
		res = res.ptr(0);	# Results.result: ConnectionResponse
	if(res == nil)
		return "registration: empty answer";
	u := res.ptr(0);
	if(u == nil)
		return "registration: empty answer";
	case res.u16(0) {
	0 =>
		cause := u.text(0);
		if(u.bit(64))
			return sys->sprint("registration refused (retry in %bds): %s", u.u64(0)/big 1000000000, cause);
		return "registration refused: " + cause;
	1 =>
		managed := "";
		if(u.bit(0))
			managed = ", remotely managed";
		log(sys->sprint("registered tunnel connection %d (%s) at %s, connection %s%s",
			idx, proto, u.text(1), fmtuuid(u.data_(0)), managed));
		return nil;
	}
	return "registration: unknown answer";
}

rpcexception(r: ref Rpc, q: int, why: string, typ: int)
{
	(b, ret) := newmsg(Mreturn, 2, 1);
	ret.setu32(0, q);
	ret.setu16(6, 1);
	e := ret.newstruct(0, 1, 1);
	e.settext(0, why);
	e.setu16(4, typ);
	r.send(b);
}

# the edge calls us: ConfigurationManager.updateConfiguration carries the
# dashboard's ingress rules
call(r: ref Rpc, c: ref Struct)
{
	q := c.u32(0);
	iface := c.u64(8);
	method := c.u16(4);
	if((iface == IFCFG || iface == IFCFD) && method == 0){
		pl := c.ptr(1);
		pa: ref Struct;
		if(pl != nil)
			pa = pl.ptr(0);
		version := 0;
		cfg: array of byte;
		if(pa != nil){
			version = pa.u32(0);
			cfg = pa.data_(0);
		}
		err := applyconfig(cfg);
		(b, ret) := newmsg(Mreturn, 2, 1);
		ret.setu32(0, q);
		ret.setu16(6, 0);
		rp := ret.newstruct(0, 0, 2);
		rs := rp.newstruct(0, 0, 1);
		ur := rs.newstruct(0, 1, 1);	# UpdateConfigurationResponse
		ur.setu32(0, version);
		if(err != nil)
			ur.settext(0, err);
		rp.newlist(1, 0, 1, 1);
		r.send(b);
		return;
	}
	rpcexception(r, q, sys->sprint("cftunnel: method %d of %bux not implemented", method, iface), 3);
}

# {"ingress": [{"hostname": h, "path": p, "service": s}, ...], ...}
applyconfig(cfg: array of byte): string
{
	if(cfg == nil)
		return nil;
	(jv, err) := json->readjson(bufio->aopen(cfg));
	if(jv == nil)
		return "config: " + err;
	ing := jv.get("ingress");
	if(ing == nil){
		c := jv.get("config");
		if(c != nil)
			ing = c.get("ingress");
	}
	if(ing == nil)
		return nil;
	nr: list of ref Rule;
	pick a := ing {
	Array =>
		for(i := 0; i < len a.a; i++){
			e := a.a[i];
			h := e.get("hostname");
			p := e.get("path");
			s := e.get("service");
			if(s == nil)
				continue;
			rl := ref Rule(nil, nil, jstr(s));
			if(h != nil)
				rl.host = jstr(h);
			if(p != nil)
				rl.path = jstr(p);
			nr = rl :: nr;
		}
	}
	remoterules = rev(nr);
	for(l := remoterules; l != nil; l = tl l)
		log(sys->sprint("ingress: %s%s -> %s", (hd l).host, (hd l).path, (hd l).svc));
	return nil;
}

#
# the streams the edge opens
#

hval(h: list of Hdr, k: string): string
{
	for(; h != nil; h = tl h){
		(n, v) := hd h;
		if(str->tolower(n) == k)
			return v;
	}
	return nil;
}

# what an incoming request asks for, whichever the transport
Req: adt {
	t:	ref Tstream;
	kind:	int;	# Khttp, Kws, Ktcp, Kcfg
	method:	string;
	host:	string;
	path:	string;
	dest:	string;	# Ktcp
	hdrs:	list of Hdr;	# the eyeball's headers
	quic:	int;
	body:	array of byte;	# bytes already read past the request (QUIC)
};

Khttp, Kws, Ktcp, Kcfg: con iota;

stream(t: ref Tstream, proto: string)
{
	{
		req: ref Req;
		if(proto == "quic"){
			rpc: int;
			(req, rpc) = quicreq(t);
			if(rpc)
				return;	# an rpc stream, served and closed
		}else
			req = h2req(t);
		if(req == nil){
			t.abort <-= 1;
			t.wr <-= nil;
			return;
		}
		dispatch(req);
	}exception e{
	"*" =>
		log("stream: " + e);
		alt { t.abort <-= 1 => ; * => ; }
	}
}

h2req(t: ref Tstream): ref Req
{
	h := t.hdrs;
	req := ref Req(t, Khttp, hval(h, ":method"), hval(h, ":authority"), hval(h, ":path"), nil, nil, 0, nil);
	up := hval(h, "cf-cloudflared-proxy-connection-upgrade");
	if(up == "update-configuration")
		req.kind = Kcfg;
	else if(up == "websocket")
		req.kind = Kws;
	else if(hval(h, "cf-cloudflared-proxy-src") != nil){
		req.kind = Ktcp;
		req.dest = req.host;
	}
	# user headers: everything but the pseudo-headers and cloudflared's own
	for(; h != nil; h = tl h){
		(n, nil) := hd h;
		if(n == nil || n[0] == ':' || str->prefix("cf-cloudflared-", n))
			continue;
		req.hdrs = hd h :: req.hdrs;
	}
	req.hdrs = revh(req.hdrs);
	return req;
}

dispatch(req: ref Req)
{
	case req.kind {
	Kcfg =>
		body := readall(req, 1024*1024);
		err := applyconfig(body);
		v := "{\"lastAppliedVersion\":0,\"err\":null}";
		if(err != nil)
			v = "{\"lastAppliedVersion\":0,\"err\":\"" + err + "\"}";
		respond(req, 200, nil, array of byte v);
		return;
	Ktcp =>
		dbg("tcp to " + req.dest);
		tcp(req, req.dest);
		return;
	}
	svc := match(req.host, req.path);
	dbg(sys->sprint("%s %s%s -> %s", req.method, req.host, req.path, svc));
	if(svc == nil){
		respond(req, 503, nil, array of byte "cftunnel: no ingress rule\n");
		return;
	}
	(scheme, rest) := str->splitstrl(svc, "://");
	if(rest != nil)
		rest = rest[3:];
	case scheme {
	"http" =>
		# the dashboard only takes URLs, so http://inferno_shell names
		# the built-in web shell there
		(hn, nil) := str->splitl(rest, ":/");
		if(hn == "inferno_shell"){
			webshell(req);
			return;
		}
		if(hn == "inferno_wm"){
			webwm(req);
			return;
		}
		httpproxy(req, rest);
	"tcp" or "ssh" or "rdp" or "smb" =>
		if(req.kind != Kws){
			respond(req, 400, nil, array of byte "cftunnel: this hostname serves a stream; use cloudflared access\n");
			return;
		}
		wsbridge(req, rest);
	* =>
		if(str->prefix("http_status:", svc)){
			respond(req, int svc[len "http_status:":], nil, nil);
			return;
		}
		if(svc == "inferno_shell"){
			webshell(req);
			return;
		}
		if(svc == "inferno_wm"){
			webwm(req);
			return;
		}
		if(svc == "hello_world"){
			respond(req, 200, ("Content-Type", "text/plain") :: nil,
				array of byte ("Hello from Inferno on " + sysname() + " through a Cloudflare Tunnel.\n"));
			return;
		}
		respond(req, 502, nil, array of byte ("cftunnel: unsupported service " + svc + "\n"));
	}
}

sysname(): string
{
	fd := sys->open("/dev/sysname", Sys->OREAD);
	if(fd == nil)
		return "the Sticky";
	b := array[64] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return "the Sticky";
	return string b[0:n];
}

match(host, path: string): string
{
	(h, nil) := str->splitl(host, ":");
	# the dashboard's routes first; a host none of them names (its
	# list ends in a catch-all 404) gets the service given here
	if(remoterules != nil){
		(svc, catchall) := match1(remoterules, h, path);
		if(svc != nil && !(catchall && rules != nil))
			return svc;
	}
	(svc, nil) := match1(rules, h, path);
	return svc;
}

# the service, and whether it came from a rule for every host and path
match1(rl: list of ref Rule, h, path: string): (string, int)
{
	for(; rl != nil; rl = tl rl){
		r := hd rl;
		if(r.host != nil && r.host != "*" && r.host != h){
			if(!(len r.host > 2 && r.host[0:2] == "*." && len h > len r.host - 1 &&
			    h[len h - (len r.host - 1):] == r.host[1:]))
				continue;
		}
		if(r.path != nil && !str->prefix(r.path, path))
			continue;
		return (r.svc, (r.host == nil || r.host == "*") && r.path == nil);
	}
	return (nil, 0);
}

# h2: the eyeball's headers go back serialized in one header; QUIC: as
# metadata
respond(req: ref Req, status: int, h: list of Hdr, body: array of byte)
{
	if(body != nil)
		h = ("Content-Length", string len body) :: h;
	sendhead(req, status, h);
	if(body != nil && len body > 0)
		req.t.wr <-= body;
	req.t.wr <-= nil;
	drain(req.t);
}

sendhead(req: ref Req, status: int, h: list of Hdr)
{
	if(req.quic){
		quicresp(req, nil, ("HttpStatus", string status) :: hdrmeta(h));
		return;
	}
	r: list of Hdr;
	for(l := h; l != nil; l = tl l){
		(n, v) := hd l;
		if(str->tolower(n) == "content-length")
			r = ("content-length", v) :: r;
	}
	r = ("cf-cloudflared-response-meta", "{\"src\":\"origin\"}") :: r;
	r = ("cf-cloudflared-response-headers", serialize(h)) :: r;
	if(status == 101)
		status = 200;
	req.t.resp <-= (":status", string status) :: r;
}

hdrmeta(h: list of Hdr): list of Hdr
{
	r: list of Hdr;
	for(; h != nil; h = tl h){
		(n, v) := hd h;
		r = ("HttpHeader:" + n, v) :: r;
	}
	return r;
}

b64raw(s: string): string
{
	e := base64->enc(array of byte s);
	while(len e > 0 && e[len e - 1] == '=')
		e = e[0:len e - 1];
	return e;
}

serialize(h: list of Hdr): string
{
	s := "";
	for(; h != nil; h = tl h){
		(n, v) := hd h;
		if(s != nil)
			s += ";";
		s += b64raw(n) + ":" + b64raw(v);
	}
	return s;
}

# keep reading until the edge ends its side (so the transport can let go)
drain(t: ref Tstream)
{
	for(;;) alt {
	a := <-t.rd =>
		if(a == nil)
			return;
	}
}

readall(req: ref Req, max: int): array of byte
{
	b := req.body;
	req.body = nil;
	for(;;){
		a := <-req.t.rd;
		if(a == nil)
			break;
		if(len b + len a > max)
			continue;
		nb := array[len b + len a] of byte;
		nb[0:] = b;
		nb[len b:] = a;
		b = nb;
	}
	return b;
}

# "h:p" or "h" -> a dial string
dialaddr(s: string, defport: string): string
{
	(h, p) := str->splitr(s, ":");
	if(h == nil || str->in('[', s) && !str->in(']', p)){
		h = s;
		p = defport;
	}else
		h = h[0:len h - 1];
	if(len h > 1 && h[0] == '[')
		h = h[1:len h - 1];
	if(h == "localhost")
		h = "127.0.0.1";
	(path, nil) := str->splitl(p, "/");
	return "tcp!" + h + "!" + path;
}

#
# origins
#

httpproxy(req: ref Req, target: string)
{
	(ok, c) := sys->dial(dialaddr(target, "80"), nil);
	if(ok < 0){
		respond(req, 502, nil, array of byte sys->sprint("cftunnel: dial %s: %r\n", target));
		return;
	}
	fd := c.dfd;
	cfd := c.cfd;
	path := req.path;
	if(path == nil)
		path = "/";
	s := req.method + " " + path + " HTTP/1.1\r\n";
	s += "Host: " + req.host + "\r\n";
	clen := -1;
	for(h := req.hdrs; h != nil; h = tl h){
		(n, v) := hd h;
		ln := str->tolower(n);
		if(ln == "host" || ln == "connection" || ln == "keep-alive" || ln == "transfer-encoding" || ln == "te" || ln == "upgrade")
			continue;
		if(ln == "content-length")
			clen = int v;
		s += n + ": " + v + "\r\n";
	}
	upgrade := req.kind == Kws;
	if(upgrade)
		s += "Connection: Upgrade\r\nUpgrade: websocket\r\n";
	else
		s += "Connection: close\r\n";
	# a body of unknown length: read it whole (browsers send a length)
	body: array of byte;
	if(!upgrade && clen < 0 && req.method != "GET" && req.method != "HEAD"){
		body = readall(req, 4*1024*1024);
		s += "Content-Length: " + string len body + "\r\n";
	}
	s += "\r\n";
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b){
		respond(req, 502, nil, array of byte "cftunnel: write to origin failed\n");
		return;
	}
	if(body != nil)
		sys->write(fd, body, len body);
	else if(!upgrade)
		spawn copyin(req, fd, nil);

	# the answer: status line and headers
	io := bufio->fopen(fd, Bufio->OREAD);
	line := io.gets('\n');
	if(line == nil){
		respond(req, 502, nil, array of byte "cftunnel: no answer from the origin\n");
		return;
	}
	(nil, w) := sys->tokenize(line, " \r\n");
	status := 502;
	if(len w >= 2)
		status = int hd tl w;
	rh: list of Hdr;
	chunked := 0;
	for(;;){
		line = io.gets('\n');
		if(line == nil || line == "\r\n" || line == "\n")
			break;
		(n, v) := str->splitl(line, ":");
		if(v == nil)
			continue;
		v = str->drop(v[1:], " \t");
		while(len v > 0 && (v[len v - 1] == '\n' || v[len v - 1] == '\r'))
			v = v[0:len v - 1];
		ln := str->tolower(n);
		if(ln == "transfer-encoding" && str->tolower(v) == "chunked"){
			chunked = 1;
			continue;
		}
		if(ln == "connection" || ln == "keep-alive")
			continue;
		rh = (n, v) :: rh;
	}
	rh = revh(rh);
	sendhead(req, status, rh);
	if(upgrade && status == 101){
		spawn copyin(req, fd, cfd);
		copyout(req.t, io, 0);
		return;
	}
	copyout(req.t, io, chunked);
	drain(req.t);
}

# the eyeball's bytes to the origin
# hang up a connection to an origin (TCP has no half-close in /net)
hangup(cfd: ref Sys->FD)
{
	# a network connection hangs up; a shell's process group dies
	if(cfd != nil && sys->fprint(cfd, "hangup") < 0)
		sys->fprint(cfd, "killgrp");
}

copyin(req: ref Req, fd: ref Sys->FD, cfd: ref Sys->FD)
{
	if(req.body != nil)
		sys->write(fd, req.body, len req.body);
	for(;;){
		a := <-req.t.rd;
		if(a == nil)
			break;
		if(sys->write(fd, a, len a) != len a){
			req.t.abort <-= 1;
			break;
		}
	}
	hangup(cfd);
}

copyout(t: ref Tstream, io: ref Iobuf, chunked: int)
{
	b := array[8192] of byte;
	if(chunked){
		for(;;){
			l := io.gets('\n');
			if(l == nil)
				break;
			(n, nil) := str->toint(str->take(l, "0-9a-fA-F"), 16);
			if(n <= 0)
				break;
			while(n > 0){
				k := n;
				if(k > len b)
					k = len b;
				k = io.read(b, k);
				if(k <= 0)
					break;
				t.wr <-= b[0:k];
				b = array[8192] of byte;
				n -= k;
			}
			io.gets('\n');
		}
	}else{
		for(;;){
			n := io.read(b, len b);
			if(n <= 0)
				break;
			t.wr <-= b[0:n];
			b = array[8192] of byte;
		}
	}
	t.wr <-= nil;
}

# WARP routing: a plain TCP stream to dest
tcp(req: ref Req, dest: string)
{
	(ok, c) := sys->dial(dialaddr(dest, "0"), nil);
	if(ok < 0){
		log(sys->sprint("tcp %s: %r", dest));
		if(req.quic)
			quicresp(req, sys->sprint("dial %s: %r", dest), nil);
		else
			req.t.resp <-= (":status", "502") :: nil;
		req.t.wr <-= nil;
		req.t.abort <-= 1;
		return;
	}
	sendhead(req, 200, nil);
	spawn copyin(req, c.dfd, c.cfd);
	b := array[8192] of byte;
	for(;;){
		n := sys->read(c.dfd, b, len b);
		if(n <= 0)
			break;
		req.t.wr <-= b[0:n];
		b = array[8192] of byte;
	}
	req.t.wr <-= nil;
}

#
# WebSocket to a TCP origin (RFC 6455, the server side): what
# `cloudflared access tcp' and Access's SSH in the browser speak
#

wsbridge(req: ref Req, target: string)
{
	key := hval(req.hdrs, "sec-websocket-key");
	defport := "22";
	(ok, c) := sys->dial(dialaddr(target, defport), nil);
	if(ok < 0){
		respond(req, 502, nil, array of byte sys->sprint("cftunnel: dial %s: %r\n", target));
		return;
	}
	h := sha1(array of byte (key + WSGUID));
	sendhead(req, 101, ("Connection", "Upgrade") :: ("Sec-Websocket-Accept", base64->enc(h)) ::
		("Upgrade", "websocket") :: nil);
	wout := chan of array of byte;	# frames to the eyeball, serialized
	spawn wswriter(req.t, wout);
	spawn wsreader(req, c.dfd, c.cfd, wout);
	b := array[8192] of byte;
	for(;;){
		n := sys->read(c.dfd, b, len b);
		if(n <= 0)
			break;
		wout <-= wsframe(2, b[0:n]);
	}
	wout <-= wsframe(8, array[] of {byte 16r03, byte 16rE8});	# close, 1000
	wout <-= nil;
}

#
# inferno_shell: an Inferno shell in the browser.  GET serves a terminal
# page; its WebSocket sends the password first (the file passfile on the
# Sticky), then lines for sh, and gets sh's output back.
#

passfile := "/data/cftunnel.pass";
password: string;	# -w: the password itself
shellfails := 0;
shelllock: chan of int;

webshell(req: ref Req)
{
	if(req.kind != Kws){
		if(req.method != "GET" && req.method != "HEAD"){
			respond(req, 405, nil, nil);
			return;
		}
		respond(req, 200, ("Content-Type", "text/html; charset=utf-8") ::
			("Cache-Control", "no-store") :: ("X-Frame-Options", "DENY") ::
			("Referrer-Policy", "no-referrer") :: nil, array of byte termpage());
		return;
	}
	key := hval(req.hdrs, "sec-websocket-key");
	h := sha1(array of byte (key + WSGUID));
	sendhead(req, 101, ("Connection", "Upgrade") :: ("Sec-Websocket-Accept", base64->enc(h)) ::
		("Upgrade", "websocket") :: nil);
	wout := chan of array of byte;
	spawn wswriter(req.t, wout);
	inp := array[2] of ref Sys->FD;
	outp := array[2] of ref Sys->FD;
	if(sys->pipe(inp) < 0 || sys->pipe(outp) < 0){
		wout <-= wsframe(1, array of byte sys->sprint("cftunnel: pipe: %r\n"));
		wout <-= wsframe(8, array[] of {byte 16r03, byte 16rF3});
		wout <-= nil;
		return;
	}
	pidc := chan of int;
	spawn shellgate(inp[1], outp[1], pidc);
	inp[1] = nil;
	outp[1] = nil;
	pid := <-pidc;
	ctl := sys->open(sys->sprint("/prog/%d/ctl", pid), Sys->OWRITE);
	spawn wsreader(req, inp[0], ctl, wout);
	inp[0] = nil;
	b := array[8192] of byte;
	for(;;){
		n := sys->read(outp[0], b, len b);
		if(n <= 0)
			break;
		wout <-= wsframe(1, utf8whole(b[0:n]));
	}
	wout <-= wsframe(8, array[] of {byte 16r03, byte 16rE8});
	wout <-= nil;
	if(ctl != nil)
		sys->fprint(ctl, "killgrp");
}

#
# inferno_wm: the screen in the browser.  GET serves a page with a
# canvas the size of the screen; its WebSocket gets the screen in strips
# (only those that changed, run-length coded) and sends the pointer
# back ("m x y buttons"), which goes to /dev/pointer as a touch would.
# There is no login: whoever reaches the address has the Sticky's
# screen.  Put the hostname behind Cloudflare Access.
#

WMSTRIP: con 16;	# rows in a strip
WMPOLL: con 400;	# ms between looks at the screen
wmviewers := 0;

webwm(req: ref Req)
{
	if(req.kind != Kws){
		if(req.method != "GET" && req.method != "HEAD"){
			respond(req, 405, nil, nil);
			return;
		}
		respond(req, 200, ("Content-Type", "text/html; charset=utf-8") ::
			("Cache-Control", "no-store") :: ("X-Frame-Options", "DENY") ::
			("Referrer-Policy", "no-referrer") :: nil, array of byte wmpage());
		return;
	}
	key := hval(req.hdrs, "sec-websocket-key");
	h := sha1(array of byte (key + WSGUID));
	sendhead(req, 101, ("Connection", "Upgrade") :: ("Sec-Websocket-Accept", base64->enc(h)) ::
		("Upgrade", "websocket") :: nil);
	wout := chan of array of byte;
	spawn wswriter(req.t, wout);
	err := "";
	if(draw == nil)
		draw = load Draw Draw->PATH;
	d: ref Display;
	if(draw != nil)
		d = Display.allocate(nil);
	p := array[2] of ref Sys->FD;
	if(d == nil || d.image == nil)
		err = sys->sprint("no screen: %r");
	else if(wmviewers >= 2)
		err = "two viewers already";
	else if(sys->pipe(p) < 0)
		err = sys->sprint("pipe: %r");
	if(err != ""){
		wout <-= wsframe(1, array of byte ("error " + err));
		wout <-= wsframe(8, array[] of {byte 16r03, byte 16rF3});
		wout <-= nil;
		return;
	}
	wmviewers++;
	log("inferno_wm: a viewer came");
	img := d.image;
	r := img.r;
	w := r.dx();
	ht := r.dy();
	bpp := img.depth / 8;
	if(bpp < 1)
		bpp = 1;
	# what the browser sends goes through a pipe: its other end closes
	# when the reader ends, however that happens
	done := chan of int;
	spawn wsreader(req, p[1], nil, wout);
	spawn wmpointer(p[0], w, ht, done);
	p = nil;
	wout <-= wsframe(1, array of byte sys->sprint("size %d %d", w, ht));
	tick := chan of int;
	quit := chan of int;
	spawn wmticker(tick, quit);
	nstrip := (ht + WMSTRIP - 1) / WMSTRIP;
	sums := array[nstrip] of {* => -1};
	buf := array[w * WMSTRIP * bpp] of byte;
	for(;;){
		alt {
		<-done =>
			break;
		<-tick =>
			for(i := 0; i < nstrip; i++){
				y0 := i * WMSTRIP;
				rows := WMSTRIP;
				if(y0 + rows > ht)
					rows = ht - y0;
				n := img.readpixels(Rect((r.min.x, r.min.y + y0), (r.max.x, r.min.y + y0 + rows)), buf);
				if(n <= 0)
					continue;
				sum := 5381;
				for(k := 0; k < n; k += bpp)
					sum = (sum * 33 + int buf[k]) & 16r3FFFFFFF;
				if(sum == sums[i])
					continue;
				sums[i] = sum;
				wout <-= wsframe(2, wmstrip(buf, n, bpp, y0, rows, w));
			}
			continue;
		}
		break;
	}
	quit <-= 1;
	wmviewers--;
	log("inferno_wm: a viewer left");
	wout <-= wsframe(8, array[] of {byte 16r03, byte 16rE8});
	wout <-= nil;
}

# 'S', y (2), rows, width (2), then (count, grey) pairs
wmstrip(buf: array of byte, n, bpp, y, rows, w: int): array of byte
{
	o := array[6 + 2 * (n / bpp)] of byte;
	o[0] = byte 'S';
	o[1] = byte (y >> 8);
	o[2] = byte y;
	o[3] = byte rows;
	o[4] = byte (w >> 8);
	o[5] = byte w;
	j := 6;
	for(i := 0; i < n; ){
		v := buf[i];
		c := 1;
		for(i += bpp; i < n && buf[i] == v && c < 255; i += bpp)
			c++;
		o[j++] = byte c;
		o[j++] = v;
	}
	return o[0:j];
}

wmticker(tick, quit: chan of int)
{
	for(;;){
		alt {
		tick <-= 1 =>
			;
		<-quit =>
			return;
		}
		sys->sleep(WMPOLL);
	}
}

# lines "m x y b" from the browser, checked, to the pointer device
wmpointer(fd: ref Sys->FD, w, h: int, done: chan of int)
{
	ptr := sys->open("/dev/pointer", Sys->OWRITE);
	b := array[512] of byte;
	rest := "";
	for(;;){
		n := sys->read(fd, b, len b);
		if(n <= 0)
			break;
		rest += string b[0:n];
		if(len rest > 4096)
			rest = "";
		for(;;){
			(l, more) := str->splitl(rest, "\n");
			if(more == nil)
				break;
			rest = more[1:];
			(nf, f) := sys->tokenize(l, " ");
			if(nf != 4 || hd f != "m" || ptr == nil)
				continue;
			x := int hd tl f;
			y := int hd tl tl f;
			bt := int hd tl tl tl f;
			if(x < 0 || x >= w || y < 0 || y >= h || bt < 0 || bt > 7)
				continue;
			sys->fprint(ptr, "m %d %d %d", x, y, bt);
		}
	}
	done <-= 1;
}

wmpage(): string
{
	return "<!DOCTYPE html>\n<html lang=en><head><meta charset=utf-8>" +
	"<meta name=viewport content='width=device-width,initial-scale=1,user-scalable=no'>" +
	"<title>" + htmlesc(sysname()) + "</title><style>" +
	"html,body{margin:0;height:100%;background:#222;color:#bbb;font:14px ui-monospace,Menlo,Consolas,monospace;overflow:hidden}" +
	"body{display:flex;align-items:center;justify-content:center}" +
	"canvas{background:#eee;image-rendering:pixelated;touch-action:none;max-width:100vw;max-height:100vh}" +
	"#s{position:fixed;left:8px;bottom:6px}</style></head><body><canvas id=c width=400 height=240></canvas><div id=s>connecting</div>" +
	"<script>\n" +
	"const c=document.getElementById('c'),g=c.getContext('2d'),s=document.getElementById('s');\n" +
	"let ws=null,W=0,H=0,down=0,last=0;\n" +
	"function fit(){if(!W)return;const k=Math.min(innerWidth/W,innerHeight/H),z=k>=1?Math.floor(k):k;c.style.width=W*z+'px';c.style.height=H*z+'px';}\n" +
	"onresize=fit;\n" +
	"function conn(){ws=new WebSocket((location.protocol=='https:'?'wss:':'ws:')+'//'+location.host+'/ws');ws.binaryType='arraybuffer';\n" +
	" ws.onopen=()=>{s.textContent='';};\n" +
	" ws.onmessage=e=>{if(typeof e.data=='string'){const f=e.data.split(' ');if(f[0]=='size'){W=c.width=+f[1];H=c.height=+f[2];fit();}else s.textContent=e.data;return;}\n" +
	"  const b=new Uint8Array(e.data);if(b[0]!=83)return;const y=b[1]<<8|b[2],n=b[3],w=b[4]<<8|b[5],im=g.createImageData(w,n),d=im.data;let o=0;\n" +
	"  for(let i=6;i+1<b.length;i+=2){const k=b[i],v=b[i+1];for(let j=0;j<k&&o<d.length;j++){d[o++]=v;d[o++]=v;d[o++]=v;d[o++]=255;}}\n" +
	"  g.putImageData(im,0,y);};\n" +
	" ws.onclose=()=>{ws=null;s.textContent='disconnected, trying again';setTimeout(conn,3000);};}\n" +
	"function put(e,b){if(!ws||ws.readyState!=1||!W)return;const r=c.getBoundingClientRect();\n" +
	" const x=Math.max(0,Math.min(W-1,Math.floor((e.clientX-r.left)*W/r.width))),y=Math.max(0,Math.min(H-1,Math.floor((e.clientY-r.top)*H/r.height)));\n" +
	" ws.send('m '+x+' '+y+' '+b+'\\n');}\n" +
	"c.onpointerdown=e=>{down=1;c.setPointerCapture(e.pointerId);put(e,1);e.preventDefault();};\n" +
	"c.onpointermove=e=>{if(!down)return;const t=Date.now();if(t-last<60)return;last=t;put(e,1);};\n" +
	"c.onpointerup=c.onpointercancel=e=>{if(down){down=0;put(e,0);}};\n" +
	"conn();\n" +
	"</script></body></html>\n";
}

# text frames must be whole UTF-8: a sequence cut at the end of a read
# is replaced (rare: sh writes lines)
utf8whole(a: array of byte): array of byte
{
	n := len a;
	i := n - 1;
	while(i >= 0 && n - i <= 3 && (int a[i] & 16rC0) == 16r80)
		i--;
	if(i >= 0 && int a[i] >= 16rC0){
		need := 2;
		if(int a[i] >= 16rF0)
			need = 4;
		else if(int a[i] >= 16rE0)
			need = 3;
		if(n - i < need)
			return array of byte (string a[0:i] + "?");
	}
	return a;
}

# the password, then sh with the pipes as its fds
shellgate(in, out: ref Sys->FD, pidc: chan of int)
{
	sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->FORKENV, nil);
	pidc <-= sys->pctl(0, nil);
	want := readpass();
	if(want == nil){
		sys->fprint(out, "cftunnel: no password set; on the Sticky: echo 'a long password' > %s\n", passfile);
		return;
	}
	b := array[256] of byte;
	n := sys->read(in, b, len b);
	if(n <= 0)
		return;
	got := b[0:n];
	if(n > 0 && got[n-1] == byte '\n')
		got = got[0:n-1];
	ok := ctcmp(got, array of byte want);
	shelllock <-= 1;
	f := shellfails;
	if(ok)
		shellfails = 0;
	else
		shellfails++;
	<-shelllock;
	if(!ok){
		# slow down guessing: 2 s, and more after repeated failures
		d := 2000;
		if(f >= 5)
			d = 30000;
		sys->sleep(d);
		sys->fprint(out, "cftunnel: wrong password\n");
		log("inferno_shell: wrong password");
		return;
	}
	log("inferno_shell: a shell was opened");
	sys->fprint(out, "\n");	# the page takes the first output as "logged in"
	sys->pctl(Sys->NEWFD, in.fd :: out.fd :: nil);
	sys->dup(in.fd, 0);
	sys->dup(out.fd, 1);
	sys->dup(out.fd, 2);
	in = out = nil;
	sys->pctl(Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	sh := load Command "/dis/sh.dis";
	if(sh == nil){
		sys->fprint(sys->fildes(2), "cftunnel: load sh: %r\n");
		return;
	}
	sh->init(nil, "sh" :: "-i" :: nil);
}

readpass(): string
{
	if(password != nil){
		if(len password < 8)
			return nil;
		return password;
	}
	fd := sys->open(passfile, Sys->OREAD);
	if(fd == nil)
		return nil;
	b := array[256] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return nil;
	s := string b[0:n];
	while(len s > 0 && (s[len s-1] == '\n' || s[len s-1] == '\r' || s[len s-1] == ' '))
		s = s[0:len s-1];
	if(len s < 8)
		return nil;	# too short to put on the internet
	return s;
}

# compare in time independent of where they differ
ctcmp(a, b: array of byte): int
{
	d := len a ^ len b;
	for(i := 0; i < len b; i++){
		x := 0;
		if(i < len a)
			x = int a[i];
		d |= x ^ int b[i];
	}
	return d == 0;
}

termpage(): string
{
	return "<!DOCTYPE html>\n<html lang=en><head><meta charset=utf-8>" +
	"<meta name=viewport content='width=device-width,initial-scale=1'>" +
	"<title>Inferno on " + htmlesc(sysname()) + "</title><style>" +
	"html,body{margin:0;height:100%;background:#111;color:#ddd;font:15px/1.35 ui-monospace,Menlo,Consolas,monospace}" +
	"#t{box-sizing:border-box;height:calc(100% - 44px);overflow-y:auto;padding:10px 12px;white-space:pre-wrap;word-break:break-all}" +
	"form{display:flex;height:44px;border-top:1px solid #333}" +
	"#p{color:#8c8;padding:0 6px 0 12px;align-self:center}" +
	"#i{flex:1;background:#111;color:#fff;border:0;outline:0;font:inherit;padding:0 12px 0 0}" +
	".s{color:#8ab}</style></head><body><div id=t></div>" +
	"<form id=f autocomplete=off><span id=p>password:</span><input id=i type=password autofocus autocapitalize=off spellcheck=false></form>" +
	"<script>\n" +
	"const t=document.getElementById('t'),i=document.getElementById('i'),p=document.getElementById('p');\n" +
	"let ws=null,authed=false,hist=[],hi=0;\n" +
	"function put(s,c){const e=document.createElement('span');if(c)e.className=c;e.textContent=s;t.appendChild(e);t.scrollTop=t.scrollHeight;}\n" +
	"function connect(pw){ws=new WebSocket((location.protocol=='https:'?'wss:':'ws:')+'//'+location.host+'/ws');\n" +
	" ws.onopen=()=>ws.send(pw+'\\n');\n" +
	" ws.onmessage=e=>{if(!authed){authed=true;p.textContent='>';i.type='text';put('connected to Inferno on " + jsesc(sysname()) + "\\n','s');}put(e.data);};\n" +
	" ws.onclose=()=>{put('\\n[closed]\\n','s');authed=false;ws=null;p.textContent='password:';i.type='password';};}\n" +
	"document.getElementById('f').onsubmit=e=>{e.preventDefault();const v=i.value;i.value='';\n" +
	" if(!ws){connect(v);return;}if(!authed)return;\n" +
	" if(v){hist.push(v);}hi=hist.length;put(v+'\\n','s');ws.send(v+'\\n');};\n" +
	"i.onkeydown=e=>{if(!authed)return;if(e.key=='ArrowUp'&&hi>0){i.value=hist[--hi];e.preventDefault();}\n" +
	" else if(e.key=='ArrowDown'){hi=Math.min(hi+1,hist.length);i.value=hist[hi]||'';e.preventDefault();}};\n" +
	"put('Inferno shell through a Cloudflare Tunnel. Type the password.\\n','s');\n" +
	"</script></body></html>\n";
}

htmlesc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++)
		case s[i] {
		'<' =>	r += "&lt;";
		'>' =>	r += "&gt;";
		'&' =>	r += "&amp;";
		'"' or '\'' =>	r += "&#39;";
		* =>	r[len r] = s[i];
		}
	return r;
}

jsesc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++)
		if((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '.' || s[i] == ' ')
			r[len r] = s[i];
	return r;
}

sha1(a: array of byte): array of byte
{
	d := array[Keyring->SHA1dlen] of byte;
	keyring->sha1(a, len a, d, nil);
	return d;
}

wsframe(op: int, p: array of byte): array of byte
{
	n := len p;
	h: array of byte;
	if(n < 126)
		h = array[] of {byte (16r80|op), byte n};
	else if(n < 65536)
		h = array[] of {byte (16r80|op), byte 126, byte (n>>8), byte n};
	else
		h = array[] of {byte (16r80|op), byte 127, byte 0, byte 0, byte 0, byte 0,
			byte (n>>24), byte (n>>16), byte (n>>8), byte n};
	f := array[len h + n] of byte;
	f[0:] = h;
	f[len h:] = p;
	return f;
}

wswriter(t: ref Tstream, c: chan of array of byte)
{
	closed := 0;
	for(;;){
		a := <-c;
		if(a == nil){
			if(!closed)
				t.wr <-= nil;
			return;
		}
		if(!closed)
			t.wr <-= a;
		if(int a[0] == (16r80|8)){
			t.wr <-= nil;
			closed = 1;
		}
	}
}

# frames from the eyeball: binary and continuation payloads to the origin
wsreader(req: ref Req, fd, cfd: ref Sys->FD, wout: chan of array of byte)
{
	buf := req.body;
	need := 2;
	for(;;){
		while(len buf < need){
			a := <-req.t.rd;
			if(a == nil){
				hangup(cfd);
				return;
			}
			nb := array[len buf + len a] of byte;
			nb[0:] = buf;
			nb[len buf:] = a;
			buf = nb;
		}
		op := int buf[0] & 16r0F;
		masked := int buf[1] & 16r80;
		n := int buf[1] & 16r7F;
		o := 2;
		if(n == 126){
			need = 4;
			if(len buf < need)
				continue;
			n = (int buf[2]<<8) | int buf[3];
			o = 4;
		}else if(n == 127){
			need = 10;
			if(len buf < need)
				continue;
			n = (int buf[6]<<24) | (int buf[7]<<16) | (int buf[8]<<8) | int buf[9];
			o = 10;
		}
		if(masked)
			o += 4;
		need = o + n;
		if(n < 0 || need > 16*1024*1024){
			req.t.abort <-= 1;
			return;
		}
		if(len buf < need)
			continue;
		p := buf[o:o+n];
		if(masked){
			m := buf[o-4:o];
			for(i := 0; i < n; i++)
				p[i] ^= m[i&3];
		}
		buf = buf[need:];
		need = 2;
		case op {
		0 or 1 or 2 =>
			if(sys->write(fd, p, n) != n){
				req.t.abort <-= 1;
				return;
			}
		8 =>
			# close: the origin hangs up, the read side in wsbridge ends
			hangup(cfd);
			wout <-= wsframe(8, p);
			drain(req.t);
			return;
		9 =>
			c := array[n] of byte;
			c[0:] = p;
			wout <-= wsframe(10, c);
		}
	}
}

#
# QUIC streams: a signature, a version, a ConnectRequest
#

# read until the buffer holds n bytes
fill(r: ref Rpc, n: int): int
{
	while(r.nbuf < n){
		a := <-r.t.rd;
		if(a == nil)
			return 0;
		if(r.nbuf + len a > len r.buf){
			nb := array[2*(r.nbuf + len a)] of byte;
			nb[0:] = r.buf[0:r.nbuf];
			r.buf = nb;
		}
		r.buf[r.nbuf:] = a;
		r.nbuf += len a;
	}
	return 1;
}

DATASIG := array[] of {byte 16r0A, byte 16r36, byte 16rCD, byte 16r12, byte 16rA1, byte 16r3E};
RPCSIG := array[] of {byte 16r52, byte 16rBB, byte 16r82, byte 16r5C, byte 16rDB, byte 16r65};

quicreq(t: ref Tstream): (ref Req, int)
{
	# data streams carry the signature and the version "01";
	# rpc streams only the signature
	r := ref Rpc(t, array[1024] of byte, 0);
	if(!fill(r, 6))
		return (nil, 0);
	sig := array[6] of byte;
	sig[0:] = r.buf[0:6];
	if(eq(sig, RPCSIG)){
		r.buf[0:] = r.buf[6:r.nbuf];
		r.nbuf -= 6;
		quicrpc(r);
		return (nil, 1);
	}
	if(!fill(r, 8))
		return (nil, 0);
	ver := string r.buf[6:8];
	r.buf[0:] = r.buf[8:r.nbuf];
	r.nbuf -= 8;
	if(ver != "01"){
		log("quic stream: protocol version " + ver);
		return (nil, 0);
	}
	if(!eq(sig, DATASIG)){
		log("quic stream: unknown signature");
		return (nil, 0);
	}
	(m, err) := r.read();
	if(m == nil){
		log("quic stream: " + err);
		return (nil, 0);
	}
	(cr, nil) := m.root();
	if(cr == nil)
		return (nil, 0);
	req := ref Req(t, Khttp, nil, nil, nil, cr.text(0), nil, 1, r.buf[0:r.nbuf]);
	case cr.u16(0) {
	0 =>	req.kind = Khttp;
	1 =>	req.kind = Kws;
	2 =>	req.kind = Ktcp;
	}
	ml := cr.lst(1);
	for(i := 0; ml != nil && i < ml.n; i++){
		e := ml.elem(i);
		k := e.text(0);
		v := e.text(1);
		case k {
		"HttpMethod" =>	req.method = v;
		"HttpHost" =>	req.host = v;
		* =>
			if(str->prefix("HttpHeader:", k))
				req.hdrs = (k[len "HttpHeader:":], v) :: req.hdrs;
		}
	}
	req.hdrs = revh(req.hdrs);
	if(req.kind != Ktcp){
		# dest is the URL: http://host/path
		(nil, rest) := str->splitstrl(req.dest, "://");
		if(rest != nil){
			(nil, p) := str->splitl(rest[3:], "/");
			req.path = p;
		}
		if(req.path == nil)
			req.path = "/";
		if(req.host == nil)
			req.host = hval(req.hdrs, "host");
	}
	return (req, 0);
}

eq(a, b: array of byte): int
{
	if(len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

quicresp(req: ref Req, err: string, meta: list of Hdr)
{
	b := Builder.new();
	cr := b.root(0, 2);
	if(err != nil)
		cr.settext(0, err);
	n := len meta;
	l := cr.newlist(1, n, 0, 2);
	for(i := 0; meta != nil; meta = tl meta){
		(k, v) := hd meta;
		l[i].settext(0, k);
		l[i++].settext(1, v);
	}
	m := b.bytes();
	a := array[8 + len m] of byte;
	a[0:] = DATASIG;
	a[6:] = array of byte "01";
	a[8:] = m;
	req.t.wr <-= a;
}

# an RPC stream from the edge: one call (updateConfiguration, or a
# session call we refuse) on CloudflaredServer
quicrpc(r: ref Rpc)
{
	for(;;){
		(m, err) := r.read();
		if(m == nil){
			if(err != "control stream closed"){
				h := "";
				for(i := 0; i < r.nbuf && i < 32; i++)
					h += sys->sprint("%.2ux", int r.buf[i]);
				log("quic rpc: " + err + " " + h);
			}
			break;
		}
		(root, rerr) := m.root();
		if(root == nil){
			log("quic rpc: " + rerr);
			break;
		}
		body := root.ptr(0);
		if(body == nil){
			h := "";
			sg := m.segs[0];
			for(i := 0; i < len sg && i < 160; i++)
				h += sys->sprint("%.2ux", int sg[i]);
			log(sys->sprint("quic rpc: %d segs, no body: %s", len m.segs, h));
			continue;
		}
		case root.u16(0) {
		Mbootstrap =>
			# answer with our one capability, CloudflaredServer
			(b, ret) := newmsg(Mreturn, 2, 1);
			ret.setu32(0, body.u32(0));
			ret.setu16(6, 0);
			pl := ret.newstruct(0, 0, 2);
			pl.setcap(0, 0);
			ct := pl.newlist(1, 1, 1, 1);
			ct[0].setu16(0, 1);	# senderHosted
			ct[0].setu32(4, 0);
			r.send(b);
		Mcall =>
			call(r, body);
		Mabort =>
			break;
		}
	}
	r.t.wr <-= nil;
}
