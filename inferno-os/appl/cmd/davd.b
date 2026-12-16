implement Davd;

#
# davd: the Sticky's files over WebDAV on the local network, so the Mac's
# Finder (Go > Connect to Server, http://sticky.local:8080) or any other
# WebDAV client mounts them with nothing installed.  HTTP Digest login
# (the password never crosses the network), and an Inferno shell in the
# browser at /shell.
#
# davd [-v] [-a addr] [-r root] [-P passfile]
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;
include "string.m";
	str: String;
include "keyring.m";
	keyring: Keyring;
include "encoding.m";
	base64: Encoding;
include "daytime.m";
	daytime: Daytime;
include "sh.m";

Davd: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

Hdr: type (string, string);

Req: adt {
	fd:	ref Sys->FD;
	io:	ref Iobuf;
	method:	string;
	target:	string;
	path:	string;	# decoded URL path, normalised: "/" or "/a/b"
	hdrs:	list of Hdr;	# names in lower case
	close:	int;
	peer:	string;
};

REALM: con "Inferno";
MAXHDR: con 100;

verbose := 0;
root := "/";
passfile := "/data/davd.pass";
nonckey: array of byte;
faillock: chan of int;
fails := 0;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	bufio = load Bufio Bufio->PATH;
	str = load String String->PATH;
	keyring = load Keyring Keyring->PATH;
	base64 = load Encoding Encoding->BASE64PATH;
	daytime = load Daytime Daytime->PATH;
	arg := load Arg Arg->PATH;
	if(bufio == nil || str == nil || keyring == nil || base64 == nil || daytime == nil || arg == nil)
		fatal(sys->sprint("cannot load a module: %r"));
	addr := "tcp!*!8080";
	arg->init(argv);
	arg->setusage("davd [-v] [-a addr] [-r root] [-P passfile]");
	while((o := arg->opt()) != 0)
		case o {
		'v' =>	verbose++;
		'a' =>	addr = arg->earg();
		'r' =>	root = arg->earg();
		'P' =>	passfile = arg->earg();
		* =>	arg->usage();
		}
	while(len root > 1 && root[len root - 1] == '/')
		root = root[0:len root - 1];
	faillock = chan[1] of int;
	nonckey = randbytes(16);
	if(readpass() == nil)
		log(sys->sprint("no password yet: echo 'a long password' > %s (8 characters or more)", passfile));
	(ok, c) := sys->announce(addr);
	if(ok < 0)
		fatal(sys->sprint("announce %s: %r", addr));
	log(sys->sprint("serving %s on %s", root, addr));
	sys->pctl(Sys->NEWPGRP, nil);
	for(;;){
		(lok, nc) := sys->listen(c);
		if(lok < 0)
			fatal(sys->sprint("listen: %r"));
		dfd := sys->open(nc.dir + "/data", Sys->ORDWR);
		if(dfd == nil)
			continue;
		spawn conn(dfd, remote(nc.dir));
	}
}

remote(dir: string): string
{
	fd := sys->open(dir + "/remote", Sys->OREAD);
	if(fd == nil)
		return "?";
	b := array[64] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return "?";
	s := string b[0:n];
	if(s[len s - 1] == '\n')
		s = s[0:len s - 1];
	return s;
}

conn(fd: ref Sys->FD, peer: string)
{
	io := bufio->fopen(fd, Bufio->OREAD);
	for(;;){
		r := readreq(fd, io, peer);
		if(r == nil)
			return;
		{
			if(!serve(r))
				return;
		}exception e{
		"*" =>
			log(peer + ": " + r.method + " " + r.path + ": " + e);
			return;
		}
		if(r.close)
			return;
	}
}

readreq(fd: ref Sys->FD, io: ref Iobuf, peer: string): ref Req
{
	l := io.gets('\n');
	while(l == "\r\n" || l == "\n")
		l = io.gets('\n');
	if(l == nil)
		return nil;
	(n, w) := sys->tokenize(l, " \r\n");
	if(n != 3)
		return nil;
	r := ref Req(fd, io, hd w, hd tl w, nil, nil, 0, peer);
	if(hd tl tl w == "HTTP/1.0")
		r.close = 1;
	for(i := 0; ; i++){
		l = io.gets('\n');
		if(l == nil || i > MAXHDR)
			return nil;
		while(len l > 0 && (l[len l - 1] == '\n' || l[len l - 1] == '\r'))
			l = l[0:len l - 1];
		if(l == nil)
			break;
		(k, v) := str->splitl(l, ":");
		if(v == nil)
			continue;
		r.hdrs = (str->tolower(k), trim(v[1:])) :: r.hdrs;
	}
	if(str->tolower(hval(r, "connection")) == "close")
		r.close = 1;
	r.path = urlpath(r.target);
	return r;
}

trim(s: string): string
{
	while(s != nil && (s[0] == ' ' || s[0] == '\t'))
		s = s[1:];
	while(s != nil && (s[len s - 1] == ' ' || s[len s - 1] == '\t'))
		s = s[0:len s - 1];
	return s;
}

hval(r: ref Req, k: string): string
{
	for(l := r.hdrs; l != nil; l = tl l)
		if((hd l).t0 == k)
			return (hd l).t1;
	return nil;
}

# "http://host/a%20b/../c?x" -> "/a b/c"; nil when it climbs out
urlpath(t: string): string
{
	if(str->prefix("http://", t) || str->prefix("https://", t)){
		(nil, t) = str->splitstrl(t, "://");
		(nil, t) = str->splitl(t[3:], "/");
	}
	(t, nil) = str->splitl(t, "?#");
	t = pctdecode(t);
	(nil, el) := sys->tokenize(t, "/");
	p := "";
	for(; el != nil; el = tl el){
		e := hd el;
		if(e == ".")
			continue;
		if(e == "..")
			return nil;
		p += "/" + e;
	}
	if(p == nil)
		p = "/";
	return p;
}

pctdecode(s: string): string
{
	b := array of byte s;
	o := array[len b] of byte;
	n := 0;
	for(i := 0; i < len b; i++){
		if(b[i] == byte '%' && i + 2 < len b && hexv(int b[i+1]) >= 0 && hexv(int b[i+2]) >= 0){
			o[n++] = byte (hexv(int b[i+1])*16 + hexv(int b[i+2]));
			i += 2;
		}else
			o[n++] = b[i];
	}
	return string o[0:n];
}

hexv(c: int): int
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

pctencode(s: string): string
{
	b := array of byte s;
	r := "";
	for(i := 0; i < len b; i++){
		c := int b[i];
		if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		    c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
			r[len r] = c;
		else
			r += sys->sprint("%%%.2X", c);
	}
	return r;
}

fspath(p: string): string
{
	if(root == "/")
		return p;
	if(p == "/")
		return root;
	return root + p;
}

#
# responses
#

reason(code: int): string
{
	case code {
	100 =>	return "Continue";
	101 =>	return "Switching Protocols";
	200 =>	return "OK";
	201 =>	return "Created";
	204 =>	return "No Content";
	207 =>	return "Multi-Status";
	400 =>	return "Bad Request";
	401 =>	return "Unauthorized";
	403 =>	return "Forbidden";
	404 =>	return "Not Found";
	405 =>	return "Method Not Allowed";
	409 =>	return "Conflict";
	412 =>	return "Precondition Failed";
	415 =>	return "Unsupported Media Type";
	500 =>	return "Internal Server Error";
	502 =>	return "Bad Gateway";
	}
	return "Status";
}

head(r: ref Req, code: int, h: list of Hdr, length: big): int
{
	s := sys->sprint("HTTP/1.1 %d %s\r\nServer: davd\r\n", code, reason(code));
	if(length >= big 0)
		s += "Content-Length: " + string length + "\r\n";
	if(r.close)
		s += "Connection: close\r\n";
	for(; h != nil; h = tl h)
		s += (hd h).t0 + ": " + (hd h).t1 + "\r\n";
	s += "\r\n";
	b := array of byte s;
	return sys->write(r.fd, b, len b) == len b;
}

respond(r: ref Req, code: int, h: list of Hdr, body: array of byte): int
{
	n := 0;
	if(body != nil)
		n = len body;
	if(!head(r, code, h, big n))
		return 0;
	if(n > 0 && r.method != "HEAD")
		return sys->write(r.fd, body, n) == n;
	return 1;
}

text(r: ref Req, code: int, s: string): int
{
	return respond(r, code, ("Content-Type", "text/plain; charset=utf-8") :: nil, array of byte s);
}

# whatever the client sent that we do not read must go, or the next
# request on the connection starts in the middle of it
discard(r: ref Req): int
{
	return readbody(r, nil) >= big 0;
}

# the request body into fd (nil: thrown away); -1 on a broken body
readbody(r: ref Req, fd: ref Sys->FD): big
{
	b := array[8192] of byte;
	tot := big 0;
	if(str->tolower(hval(r, "transfer-encoding")) == "chunked"){
		for(;;){
			l := r.io.gets('\n');
			if(l == nil)
				return big -1;
			(l, nil) = str->splitl(l, ";\r\n");
			(n, nil) := str->toint(trim(l), 16);
			if(n < 0)
				return big -1;
			if(n == 0){
				while((l = r.io.gets('\n')) != nil && l != "\r\n" && l != "\n")
					;
				return tot;
			}
			if(copyn(r, fd, big n, b) < 0)
				return big -1;
			tot += big n;
			r.io.gets('\n');
		}
	}
	cl := hval(r, "content-length");
	if(cl == nil)
		return big 0;
	n := big cl;
	if(n < big 0)
		return big -1;
	if(copyn(r, fd, n, b) < 0)
		return big -1;
	return n;
}

copyn(r: ref Req, fd: ref Sys->FD, n: big, b: array of byte): int
{
	while(n > big 0){
		m := len b;
		if(big m > n)
			m = int n;
		k := r.io.read(b, m);
		if(k <= 0)
			return -1;
		if(fd != nil && sys->write(fd, b, k) != k){
			fd = nil;	# keep reading so the connection stays in step
			r.close = 1;
		}
		n -= big k;
	}
	if(fd == nil && r.close)
		return -1;
	return 0;
}

#
# login: HTTP Digest (RFC 7616, MD5, qop=auth).  The nonce is the time
# and a MAC of it, so nothing is kept per client.
#

readpass(): string
{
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
		return nil;
	return s;
}

randbytes(n: int): array of byte
{
	b := array[n] of byte;
	fd := sys->open("/dev/random", Sys->OREAD);
	if(fd == nil || sys->read(fd, b, n) != n)
		for(i := 0; i < n; i++)
			b[i] = byte (sys->millisec() * (i + 7));
	return b;
}

hex(a: array of byte): string
{
	s := "";
	for(i := 0; i < len a; i++)
		s += sys->sprint("%.2x", int a[i]);
	return s;
}

md5(s: string): string
{
	b := array of byte s;
	d := array[Keyring->MD5dlen] of byte;
	keyring->md5(b, len b, d, nil);
	return hex(d);
}

mknonce(t: int): string
{
	ts := sys->sprint("%.8ux", t);
	b := array of byte ts;
	d := array[Keyring->MD5dlen] of byte;
	keyring->hmac_md5(b, len b, nonckey, d, nil);
	return ts + hex(d);
}

# 1 good, 0 not, -1 good but old (the client retries with the new nonce)
noncestate(n: string): int
{
	if(len n != 8 + 32)
		return 0;
	(t, rest) := str->toint(n[0:8], 16);
	if(rest != nil || mknonce(t) != n)
		return 0;
	if(daytime->now() - t > 3600)
		return -1;
	return 1;
}

challenge(r: ref Req, stale: int): int
{
	c := "Digest realm=\"" + REALM + "\", qop=\"auth\", algorithm=MD5, nonce=\"" +
		mknonce(daytime->now()) + "\"";
	if(stale)
		c += ", stale=true";
	return respond(r, 401, ("WWW-Authenticate", c) :: ("Content-Type", "text/plain") :: nil,
		array of byte "login needed\n");
}

# the Authorization header's name=value pairs
params(s: string): list of Hdr
{
	l: list of Hdr;
	while(s != nil){
		s = trim(s);
		(k, rest) := str->splitl(s, "=");
		if(rest == nil)
			break;
		k = str->tolower(trim(k));
		rest = trim(rest[1:]);
		v: string;
		if(rest != nil && rest[0] == '"'){
			i := 1;
			while(i < len rest && rest[i] != '"'){
				if(rest[i] == '\\' && i + 1 < len rest)
					i++;
				v[len v] = rest[i++];
			}
			rest = rest[i+1:];
		}else
			(v, rest) = str->splitl(rest, ",");
		l = (k, trim(v)) :: l;
		(nil, s) = str->splitl(rest, ",");
		if(s != nil)
			s = s[1:];
	}
	return l;
}

pval(l: list of Hdr, k: string): string
{
	for(; l != nil; l = tl l)
		if((hd l).t0 == k)
			return (hd l).t1;
	return nil;
}

# 1: in; 0: a reply was sent (a challenge), the request is over
authorised(r: ref Req): int
{
	a := hval(r, "authorization");
	if(a == nil || !str->prefix("digest ", str->tolower(a))){
		discard(r);
		challenge(r, 0);
		return 0;
	}
	pw := readpass();
	p := params(a[7:]);
	user := pval(p, "username");
	nonce := pval(p, "nonce");
	uri := pval(p, "uri");
	resp := pval(p, "response");
	qop := pval(p, "qop");
	nc := pval(p, "nc");
	cnonce := pval(p, "cnonce");
	ns := noncestate(nonce);
	ok := 0;
	if(pw != nil && user != nil && resp != nil && ns != 0 && pval(p, "realm") == REALM){
		ha1 := md5(user + ":" + REALM + ":" + pw);
		ha2 := md5(r.method + ":" + uri);
		want: string;
		if(qop == "auth")
			want = md5(ha1 + ":" + nonce + ":" + nc + ":" + cnonce + ":" + qop + ":" + ha2);
		else
			want = md5(ha1 + ":" + nonce + ":" + ha2);
		ok = ctcmp(array of byte str->tolower(resp), array of byte want);
	}
	if(ok && ns < 0){
		discard(r);
		challenge(r, 1);
		return 0;
	}
	faillock <-= 1;
	f := fails;
	if(ok)
		fails = 0;
	else
		fails++;
	<-faillock;
	if(ok)
		return 1;
	log(r.peer + ": wrong password");
	discard(r);
	# slow down guessing: 2 s, and 30 s after five in a row
	d := 2000;
	if(f >= 5)
		d = 30000;
	sys->sleep(d);
	challenge(r, 0);
	return 0;
}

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

#
# methods
#

ALLOW: con "OPTIONS, GET, HEAD, PUT, DELETE, MKCOL, COPY, MOVE, PROPFIND, PROPPATCH, LOCK, UNLOCK";

# 0: the connection is no good any more
serve(r: ref Req): int
{
	if(verbose)
		log(r.peer + ": " + r.method + " " + r.target);
	if(r.path == nil){
		discard(r);
		return text(r, 403, "no\n");
	}
	if(r.path == "/shell" || r.path == "/ws"){
		if(r.path == "/ws" && str->tolower(hval(r, "upgrade")) == "websocket"){
			webshell(r);
			return 0;
		}
		discard(r);
		return respond(r, 200, ("Content-Type", "text/html; charset=utf-8") ::
			("Cache-Control", "no-store") :: ("X-Frame-Options", "DENY") :: nil,
			array of byte termpage());
	}
	if(!authorised(r))
		return !r.close;
	p := fspath(r.path);
	case r.method {
	"OPTIONS" =>
		discard(r);
		return respond(r, 200, ("DAV", "1, 2") :: ("MS-Author-Via", "DAV") :: ("Allow", ALLOW) :: nil, nil);
	"GET" or "HEAD" =>
		discard(r);
		return get(r, p);
	"PUT" =>
		return put(r, p);
	"DELETE" =>
		discard(r);
		(ok, nil) := sys->stat(p);
		if(ok < 0)
			return text(r, 404, "not found\n");
		if(rmall(p) < 0)
			return text(r, 403, sys->sprint("%r\n"));
		return respond(r, 204, nil, nil);
	"MKCOL" =>
		discard(r);
		(ok, nil) := sys->stat(p);
		if(ok >= 0)
			return text(r, 405, "exists\n");
		fd := sys->create(p, Sys->OREAD, Sys->DMDIR|8r775);
		if(fd == nil)
			return text(r, conflict(p), sys->sprint("%r\n"));
		return respond(r, 201, nil, nil);
	"COPY" or "MOVE" =>
		discard(r);
		return copymove(r, p);
	"PROPFIND" =>
		discard(r);
		return propfind(r, p);
	"PROPPATCH" =>
		discard(r);
		(ok, nil) := sys->stat(p);
		if(ok < 0)
			return text(r, 404, "not found\n");
		x := "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>" +
			xmlesc(pctencode(r.path)) + "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>\n";
		return respond(r, 207, ("Content-Type", "application/xml; charset=utf-8") :: nil, array of byte x);
	"LOCK" =>
		discard(r);
		# no real locks (one user): a token so clients go on writing;
		# a lock on a new name makes an empty file, as clients expect
		code := 200;
		(ok, nil) := sys->stat(p);
		if(ok < 0){
			fd := sys->create(p, Sys->OWRITE, 8r664);
			if(fd == nil)
				return text(r, conflict(p), sys->sprint("%r\n"));
			code = 201;
		}
		tok := "opaquelocktoken:" + hex(randbytes(16));
		x := "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>" +
			"<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>0</D:depth>" +
			"<D:timeout>Second-3600</D:timeout><D:locktoken><D:href>" + tok + "</D:href></D:locktoken>" +
			"<D:lockroot><D:href>" + xmlesc(pctencode(r.path)) + "</D:href></D:lockroot>" +
			"</D:activelock></D:lockdiscovery></D:prop>\n";
		return respond(r, code, ("Lock-Token", "<" + tok + ">") ::
			("Content-Type", "application/xml; charset=utf-8") :: nil, array of byte x);
	"UNLOCK" =>
		discard(r);
		return respond(r, 204, nil, nil);
	}
	discard(r);
	return respond(r, 405, ("Allow", ALLOW) :: nil, nil);
}

# 409 when the parent is missing, 403 otherwise
conflict(p: string): int
{
	(d, nil) := str->splitr(p, "/");
	if(d == nil)
		return 403;
	if(len d > 1)
		d = d[0:len d - 1];
	(ok, nil) := sys->stat(d);
	if(ok < 0)
		return 409;
	return 403;
}

get(r: ref Req, p: string): int
{
	(ok, d) := sys->stat(p);
	if(ok < 0)
		return text(r, 404, "not found\n");
	if(d.mode & Sys->DMDIR)
		return listing(r, p);
	fd := sys->open(p, Sys->OREAD);
	if(fd == nil)
		return text(r, 403, sys->sprint("%r\n"));
	ct := ("Content-Type", ctype(d.name));
	lm := ("Last-Modified", httpdate(d.mtime));
	if(d.length > big 0){
		if(!head(r, 200, ct :: lm :: nil, d.length))
			return 0;
		if(r.method == "HEAD")
			return 1;
		b := array[8192] of byte;
		n := d.length;
		while(n > big 0){
			m := len b;
			if(big m > n)
				m = int n;
			k := sys->read(fd, b, m);
			if(k <= 0){
				# shorter than it said: pad so the framing holds
				for(i := 0; i < m; i++)
					b[i] = byte 0;
				k = m;
			}
			if(sys->write(r.fd, b, k) != k)
				return 0;
			n -= big k;
		}
		return 1;
	}
	# devices and synthetic files say 0: read what comes, for a while
	body := readsome(fd, 1024*1024, 3000);
	return respond(r, 200, ct :: nil, body);
}

# up to max bytes, giving up after ms without data (a read that blocks,
# such as /dev/cons, is left behind)
readsome(fd: ref Sys->FD, max, ms: int): array of byte
{
	c := chan of array of byte;
	spawn reader(fd, c, max);
	out: array of byte;
	t := chan of int;
	spawn timer(t, ms);
	for(;;) alt {
	a := <-c =>
		if(a == nil)
			return out;
		nb := array[len out + len a] of byte;
		nb[0:] = out;
		nb[len out:] = a;
		out = nb;
	<-t =>
		return out;
	}
}

reader(fd: ref Sys->FD, c: chan of array of byte, max: int)
{
	b := array[8192] of byte;
	tot := 0;
	for(;;){
		if(tot >= max){
			alt { c <-= nil => ; * => ; }
			return;
		}
		n := sys->read(fd, b, len b);
		if(n <= 0){
			alt { c <-= nil => ; * => ; }
			return;
		}
		a := array[n] of byte;
		a[0:] = b[0:n];
		tot += n;
		alt {
		c <-= a => ;
		* =>	return;	# nobody listens any more
		}
	}
}

timer(c: chan of int, ms: int)
{
	sys->sleep(ms);
	alt { c <-= 1 => ; * => ; }
}

listing(r: ref Req, p: string): int
{
	ents := readdir(p);
	s := "<!DOCTYPE html>\n<html><head><meta charset=utf-8><title>" + htmlesc(r.path) +
		"</title></head><body style='font:15px ui-monospace,Menlo,monospace'><h3>" + htmlesc(r.path) + "</h3>\n";
	base := r.path;
	if(base != "/")
		base += "/";
	if(r.path != "/")
		s += "<a href='..'>..</a><br>\n";
	for(; ents != nil; ents = tl ents){
		d := hd ents;
		n := d.name;
		if(d.mode & Sys->DMDIR)
			n += "/";
		s += "<a href='" + htmlesc(pctencode(base + n)) + "'>" + htmlesc(n) + "</a><br>\n";
	}
	s += "</body></html>\n";
	return respond(r, 200, ("Content-Type", "text/html; charset=utf-8") :: nil, array of byte s);
}

readdir(p: string): list of Sys->Dir
{
	fd := sys->open(p, Sys->OREAD);
	if(fd == nil)
		return nil;
	l: list of Sys->Dir;
	for(;;){
		(n, a) := sys->dirread(fd);
		if(n <= 0)
			break;
		for(i := 0; i < n; i++)
			l = a[i] :: l;
	}
	# sorted by name
	r: list of Sys->Dir;
	while(l != nil){
		best := hd l;
		rest: list of Sys->Dir;
		for(m := tl l; m != nil; m = tl m){
			if((hd m).name > best.name){
				rest = best :: rest;
				best = hd m;
			}else
				rest = hd m :: rest;
		}
		r = best :: r;
		l = rest;
	}
	return r;
}

put(r: ref Req, p: string): int
{
	(ok, d) := sys->stat(p);
	if(ok >= 0 && (d.mode & Sys->DMDIR)){
		discard(r);
		return text(r, 405, "a directory\n");
	}
	fd := sys->create(p, Sys->OWRITE, 8r664);
	if(fd == nil){
		code := conflict(p);
		e := sys->sprint("%r\n");
		discard(r);
		return text(r, code, e);
	}
	if(str->tolower(hval(r, "expect")) == "100-continue"){
		b := array of byte "HTTP/1.1 100 Continue\r\n\r\n";
		if(sys->write(r.fd, b, len b) != len b)
			return 0;
	}
	n := readbody(r, fd);
	fd = nil;
	if(n < big 0){
		r.close = 1;
		text(r, 500, "the body was cut short, or the write failed\n");
		return 0;
	}
	if(verbose)
		log(r.peer + ": wrote " + p + " (" + string n + " bytes)");
	if(ok >= 0)
		return respond(r, 204, nil, nil);
	return respond(r, 201, nil, nil);
}

rmall(p: string): int
{
	(ok, d) := sys->stat(p);
	if(ok < 0)
		return -1;
	if(d.mode & Sys->DMDIR)
		for(l := readdir(p); l != nil; l = tl l)
			rmall(p + "/" + (hd l).name);
	return sys->remove(p);
}

copymove(r: ref Req, p: string): int
{
	dst := hval(r, "destination");
	if(dst == nil)
		return text(r, 400, "no Destination\n");
	dp := urlpath(dst);
	if(dp == nil || dp == "/")
		return text(r, 403, "bad Destination\n");
	q := fspath(dp);
	if(q == p)
		return text(r, 403, "same file\n");
	if(str->prefix(p + "/", q))
		return text(r, 403, "into itself\n");
	(ok, nil) := sys->stat(p);
	if(ok < 0)
		return text(r, 404, "not found\n");
	(exists, nil) := sys->stat(q);
	if(exists >= 0){
		if(hval(r, "overwrite") == "F")
			return text(r, 412, "exists\n");
		if(rmall(q) < 0)
			return text(r, 403, sys->sprint("%r\n"));
	}
	if(r.method == "MOVE"){
		# a rename in the same directory is a wstat; elsewhere a copy
		(pd, nil) := str->splitr(p, "/");
		(qd, qn) := str->splitr(q, "/");
		if(pd == qd){
			nd := sys->nulldir;
			nd.name = qn;
			if(sys->wstat(p, nd) < 0)
				return text(r, 403, sys->sprint("%r\n"));
		}else{
			if(cpall(p, q) < 0)
				return text(r, conflict(q), sys->sprint("%r\n"));
			if(rmall(p) < 0)
				return text(r, 403, sys->sprint("%r\n"));
		}
	}else if(cpall(p, q) < 0)
		return text(r, conflict(q), sys->sprint("%r\n"));
	if(exists >= 0)
		return respond(r, 204, nil, nil);
	return respond(r, 201, nil, nil);
}

cpall(p, q: string): int
{
	(ok, d) := sys->stat(p);
	if(ok < 0)
		return -1;
	if(d.mode & Sys->DMDIR){
		if(sys->create(q, Sys->OREAD, Sys->DMDIR|8r775) == nil)
			return -1;
		for(l := readdir(p); l != nil; l = tl l)
			if(cpall(p + "/" + (hd l).name, q + "/" + (hd l).name) < 0)
				return -1;
		return 0;
	}
	in := sys->open(p, Sys->OREAD);
	if(in == nil)
		return -1;
	out := sys->create(q, Sys->OWRITE, 8r664);
	if(out == nil)
		return -1;
	b := array[8192] of byte;
	while((n := sys->read(in, b, len b)) > 0)
		if(sys->write(out, b, n) != n)
			return -1;
	return 0;
}

propfind(r: ref Req, p: string): int
{
	(ok, d) := sys->stat(p);
	if(ok < 0)
		return text(r, 404, "not found\n");
	s := "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\">\n";
	s += propentry(r.path, d);
	if((d.mode & Sys->DMDIR) && hval(r, "depth") != "0"){
		base := r.path;
		if(base != "/")
			base += "/";
		for(l := readdir(p); l != nil; l = tl l)
			s += propentry(base + (hd l).name, hd l);
	}
	s += "</D:multistatus>\n";
	return respond(r, 207, ("Content-Type", "application/xml; charset=utf-8") :: nil, array of byte s);
}

propentry(path: string, d: Sys->Dir): string
{
	href := pctencode(path);
	name := d.name;
	if(path == "/")
		name = "/";
	rt := "<D:resourcetype/>";
	if(d.mode & Sys->DMDIR){
		rt = "<D:resourcetype><D:collection/></D:resourcetype>";
		if(href != "/")
			href += "/";
	}
	s := "<D:response><D:href>" + xmlesc(href) + "</D:href><D:propstat><D:prop>" +
		"<D:displayname>" + xmlesc(name) + "</D:displayname>" + rt +
		"<D:getlastmodified>" + httpdate(d.mtime) + "</D:getlastmodified>" +
		"<D:creationdate>" + isodate(d.mtime) + "</D:creationdate>" +
		"<D:getetag>\"" + sys->sprint("%bux-%ux", d.qid.path, d.qid.vers) + "\"</D:getetag>";
	if(!(d.mode & Sys->DMDIR))
		s += "<D:getcontentlength>" + string d.length + "</D:getcontentlength>" +
			"<D:getcontenttype>" + ctype(d.name) + "</D:getcontenttype>";
	s += "<D:supportedlock><D:lockentry><D:lockscope><D:exclusive/></D:lockscope>" +
		"<D:locktype><D:write/></D:locktype></D:lockentry></D:supportedlock>" +
		"</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n";
	return s;
}

DAYS := array[] of {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
MONS := array[] of {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

httpdate(t: int): string
{
	tm := daytime->gmt(t);
	return sys->sprint("%s, %.2d %s %d %.2d:%.2d:%.2d GMT", DAYS[tm.wday], tm.mday, MONS[tm.mon],
		tm.year + 1900, tm.hour, tm.min, tm.sec);
}

isodate(t: int): string
{
	tm := daytime->gmt(t);
	return sys->sprint("%d-%.2d-%.2dT%.2d:%.2d:%.2dZ", tm.year + 1900, tm.mon + 1, tm.mday,
		tm.hour, tm.min, tm.sec);
}

ctype(name: string): string
{
	(nil, ext) := str->splitr(name, ".");
	case str->tolower(ext) {
	"txt" or "b" or "m" or "sh" or "md" or "c" or "h" =>
		return "text/plain; charset=utf-8";
	"html" or "htm" =>
		return "text/html; charset=utf-8";
	"png" =>	return "image/png";
	"jpg" or "jpeg" =>	return "image/jpeg";
	"gif" =>	return "image/gif";
	"pdf" =>	return "application/pdf";
	"json" =>	return "application/json";
	}
	return "application/octet-stream";
}

xmlesc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++)
		case s[i] {
		'<' =>	r += "&lt;";
		'>' =>	r += "&gt;";
		'&' =>	r += "&amp;";
		'"' =>	r += "&quot;";
		* =>	r[len r] = s[i];
		}
	return r;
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

#
# /shell: a terminal page; its WebSocket (/ws) carries the password
# first, then an Inferno shell
#

WSGUID: con "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

webshell(r: ref Req)
{
	key := hval(r, "sec-websocket-key");
	d := array[Keyring->SHA1dlen] of byte;
	kb := array of byte (key + WSGUID);
	keyring->sha1(kb, len kb, d, nil);
	r.close = 1;
	if(!head(r, 101, ("Upgrade", "websocket") :: ("Connection", "Upgrade") ::
	    ("Sec-WebSocket-Accept", base64->enc(d)) :: nil, big -1))
		return;
	wout := chan of array of byte;
	spawn wswriter(r.fd, wout);
	inp := array[2] of ref Sys->FD;
	outp := array[2] of ref Sys->FD;
	if(sys->pipe(inp) < 0 || sys->pipe(outp) < 0){
		wout <-= nil;
		return;
	}
	pidc := chan of int;
	spawn shellgate(inp[1], outp[1], pidc, r.peer);
	inp[1] = nil;
	outp[1] = nil;
	pid := <-pidc;
	ctl := sys->open(sys->sprint("/prog/%d/ctl", pid), Sys->OWRITE);
	spawn wsreader(r, inp[0], ctl, wout);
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

shellgate(in, out: ref Sys->FD, pidc: chan of int, peer: string)
{
	sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->FORKENV, nil);
	pidc <-= sys->pctl(0, nil);
	want := readpass();
	if(want == nil){
		sys->fprint(out, "davd: no password set; on the Sticky: echo 'a long password' > %s\n", passfile);
		return;
	}
	b := array[256] of byte;
	n := sys->read(in, b, len b);
	if(n <= 0)
		return;
	got := b[0:n];
	if(got[n-1] == byte '\n')
		got = got[0:n-1];
	ok := ctcmp(got, array of byte want);
	faillock <-= 1;
	f := fails;
	if(ok)
		fails = 0;
	else
		fails++;
	<-faillock;
	if(!ok){
		d := 2000;
		if(f >= 5)
			d = 30000;
		sys->sleep(d);
		sys->fprint(out, "davd: wrong password\n");
		log(peer + ": shell: wrong password");
		return;
	}
	log(peer + ": a shell was opened");
	sys->fprint(out, "\n");	# the page takes the first output as "logged in"
	sys->pctl(Sys->NEWFD, in.fd :: out.fd :: nil);
	sys->dup(in.fd, 0);
	sys->dup(out.fd, 1);
	sys->dup(out.fd, 2);
	in = out = nil;
	sys->pctl(Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	sh := load Command "/dis/sh.dis";
	if(sh == nil){
		sys->fprint(sys->fildes(2), "davd: load sh: %r\n");
		return;
	}
	sh->init(nil, "sh" :: "-i" :: nil);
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

wswriter(fd: ref Sys->FD, c: chan of array of byte)
{
	for(;;){
		a := <-c;
		if(a == nil)
			return;
		if(fd != nil && sys->write(fd, a, len a) != len a)
			fd = nil;
		if(int a[0] == (16r80|8) && fd != nil){
			sys->fprint(fd, "");
			fd = nil;
		}
	}
}

wsreader(r: ref Req, fd, cfd: ref Sys->FD, wout: chan of array of byte)
{
	hdr := array[14] of byte;
	for(;;){
		if(full(r.io, hdr[0:2]) < 0)
			break;
		op := int hdr[0] & 16r0F;
		masked := int hdr[1] & 16r80;
		n := int hdr[1] & 16r7F;
		if(n == 126){
			if(full(r.io, hdr[2:4]) < 0)
				break;
			n = (int hdr[2]<<8) | int hdr[3];
		}else if(n == 127){
			if(full(r.io, hdr[2:10]) < 0)
				break;
			n = (int hdr[6]<<24) | (int hdr[7]<<16) | (int hdr[8]<<8) | int hdr[9];
		}
		if(n < 0 || n > 1024*1024)
			break;
		m := array[4] of byte;
		if(masked && full(r.io, m) < 0)
			break;
		p := array[n] of byte;
		if(full(r.io, p) < 0)
			break;
		if(masked)
			for(i := 0; i < n; i++)
				p[i] ^= m[i&3];
		case op {
		0 or 1 or 2 =>
			if(sys->write(fd, p, n) != n)
				break;
		8 =>
			wout <-= wsframe(8, p);
			hangup(cfd);
			return;
		9 =>
			wout <-= wsframe(10, p);
		}
	}
	hangup(cfd);
}

full(io: ref Iobuf, a: array of byte): int
{
	for(o := 0; o < len a; ){
		n := io.read(a[o:], len a - o);
		if(n <= 0)
			return -1;
		o += n;
	}
	return 0;
}

hangup(cfd: ref Sys->FD)
{
	if(cfd != nil)
		sys->fprint(cfd, "killgrp");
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

jsesc(s: string): string
{
	r := "";
	for(i := 0; i < len s; i++)
		if((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '.' || s[i] == ' ')
			r[len r] = s[i];
	return r;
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
	"put('Inferno shell on the local network. Type the password.\\n','s');\n" +
	"</script></body></html>\n";
}

log(s: string)
{
	sys->fprint(sys->fildes(2), "davd: %s\n", s);
}

fatal(s: string)
{
	log(s);
	raise "fail:" + s;
}
