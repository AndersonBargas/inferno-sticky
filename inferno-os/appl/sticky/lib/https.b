implement Https;

#
# GET over HTTPS, following redirects (module/https.m).
#
# One request per connection, HTTP/1.1 with "Connection: close": what
# the updater fetches is a handful of files, and a fresh connection per
# file keeps this small.  The TLS client is cftls (one implementation
# for Charon, cftunnel and this); the roots are the Mozilla list.
#

include "sys.m";
	sys: Sys;

include "cftls.m";
	tls: Cftls;

include "https.m";

MAXREDIR: con 6;
MAXHDR: con 16*1024;	# a GitHub redirect carries a long signed URL

inited := 0;

init(): string
{
	if(inited)
		return nil;
	sys = load Sys Sys->PATH;
	tls = load Cftls Cftls->PATH;
	if(tls == nil)
		return sys->sprint("cannot load %s: %r", Cftls->PATH);
	ca := CAFILE;
	if(sys->stat(LOCALCA).t0 >= 0)
		ca = joinroots();
	e := tls->init(ca);
	if(e != nil)
		return e;
	inited = 1;
	return nil;
}

# the Mozilla roots and the unit's own, as one file for cftls
joinroots(): string
{
	tmp := "/tmp/https-ca.pem";
	out := sys->create(tmp, Sys->OWRITE, 8r644);
	if(out == nil)
		return CAFILE;
	buf := array[Sys->ATOMICIO] of byte;
	for(l := CAFILE :: LOCALCA :: nil; l != nil; l = tl l){
		in := sys->open(hd l, Sys->OREAD);
		if(in == nil)
			continue;
		while((n := sys->read(in, buf, len buf)) > 0)
			sys->write(out, buf, n);
		sys->write(out, array of byte "\n", 1);
	}
	return tmp;
}

get(url: string): (ref Sys->FD, int, string)
{
	if(!inited && (e := init()) != nil)
		return (nil, -1, e);
	for(n := 0; n < MAXREDIR; n++){
		(scheme, host, port, path, err) := parseurl(url);
		if(err != nil)
			return (nil, -1, err);
		(fd, status, hdrs, rest, re) := request(scheme, host, port, path);
		if(re != nil)
			return (nil, -1, re);
		case status {
		301 or 302 or 303 or 307 or 308 =>
			loc := header(hdrs, "location");
			if(loc == nil)
				return (nil, -1, sys->sprint("%s: redirect without a location", host));
			if(loc[0] == '/')
				loc = scheme+"://"+host+portstr(scheme, port)+loc;
			url = loc;
			continue;
		200 =>
			;
		* =>
			return (nil, -1, sys->sprint("%s: HTTP %d", host, status));
		}
		length := -1;
		if((cl := header(hdrs, "content-length")) != nil)
			length = int cl;
		te := lower(header(hdrs, "transfer-encoding"));
		if(te != nil && te != "identity"){
			if(!contains(te, "chunked"))
				return (nil, -1, "unknown transfer encoding "+te);
			return (dechunk(fd, rest), -1, nil);
		}
		if(rest != nil && len rest > 0)
			return (prefixed(fd, rest, length), length, nil);
		return (fd, length, nil);
	}
	return (nil, -1, "too many redirects");
}

portstr(scheme: string, port: string): string
{
	if((scheme == "https" && port == "443") || (scheme == "http" && port == "80"))
		return "";
	return ":"+port;
}

# scheme://host[:port]/path
parseurl(url: string): (string, string, string, string, string)
{
	scheme := "";
	for(i := 0; i < len url; i++)
		if(url[i] == ':')
			break;
	if(i+3 > len url || url[i:i+3] != "://")
		return (nil, nil, nil, nil, "bad URL "+url);
	scheme = lower(url[0:i]);
	rest := url[i+3:];
	host := rest;
	path := "/";
	for(i = 0; i < len rest; i++)
		if(rest[i] == '/' || rest[i] == '?'){
			host = rest[0:i];
			path = rest[i:];
			if(path[0] == '?')
				path = "/"+path;
			break;
		}
	port := "443";
	if(scheme == "http")
		port = "80";
	else if(scheme != "https")
		return (nil, nil, nil, nil, "not an https URL: "+url);
	for(i = 0; i < len host; i++)
		if(host[i] == ':'){
			port = host[i+1:];
			host = host[0:i];
			break;
		}
	if(host == nil)
		return (nil, nil, nil, nil, "bad URL "+url);
	return (scheme, host, port, path, nil);
}

# connect, send the GET, read the status line and the headers; rest is
# what came after the headers in the last read
request(scheme, host, port, path: string): (ref Sys->FD, int, list of (string, string), array of byte, string)
{
	(ok, c) := sys->dial("tcp!"+host+"!"+port, nil);
	if(ok < 0)
		return (nil, 0, nil, nil, sys->sprint("cannot reach %s: %r", host));
	fd := c.dfd;
	if(scheme == "https"){
		e: string;
		(fd, e) = tls->client(c.dfd, host, "http/1.1" :: nil);
		if(fd == nil)
			return (nil, 0, nil, nil, host+": "+e);
	}
	req := "GET "+path+" HTTP/1.1\r\n"+
		"Host: "+host+"\r\n"+
		"User-Agent: "+AGENT+"\r\n"+
		"Accept: */*\r\n"+
		"Accept-Encoding: identity\r\n"+
		"Connection: close\r\n\r\n";
	b := array of byte req;
	if(sys->write(fd, b, len b) != len b)
		return (nil, 0, nil, nil, sys->sprint("%s: write: %r", host));

	buf := array[MAXHDR] of byte;
	n := 0;
	end := -1;
	while(end < 0){
		if(n == len buf)
			return (nil, 0, nil, nil, host+": header too long");
		m := sys->read(fd, buf[n:], len buf - n);
		if(m <= 0)
			return (nil, 0, nil, nil, sys->sprint("%s: connection closed before the reply", host));
		for(i := n-3; i < n+m-3; i++)
			if(i >= 0 && buf[i] == byte '\r' && buf[i+1] == byte '\n' && buf[i+2] == byte '\r' && buf[i+3] == byte '\n'){
				end = i;
				break;
			}
		n += m;
	}
	(nil, lines) := sys->tokenize(string buf[0:end], "\r\n");
	if(lines == nil)
		return (nil, 0, nil, nil, host+": empty reply");
	(nf, f) := sys->tokenize(hd lines, " ");
	if(nf < 2 || len hd f < 5 || (hd f)[0:5] != "HTTP/")
		return (nil, 0, nil, nil, host+": not an HTTP reply");
	status := int hd tl f;
	hdrs: list of (string, string);
	for(lines = tl lines; lines != nil; lines = tl lines){
		l := hd lines;
		for(i := 0; i < len l; i++)
			if(l[i] == ':')
				break;
		if(i < len l)
			hdrs = (lower(l[0:i]), trim(l[i+1:])) :: hdrs;
	}
	return (fd, status, hdrs, buf[end+4:n], nil);
}

header(h: list of (string, string), name: string): string
{
	for(; h != nil; h = tl h){
		(k, v) := hd h;
		if(k == name)
			return v;
	}
	return nil;
}

# the bytes read with the headers, then the rest of the connection
prefixed(fd: ref Sys->FD, first: array of byte, nil: int): ref Sys->FD
{
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		return nil;
	spawn copier(fd, first, p[1]);
	return p[0];
}

copier(fd: ref Sys->FD, first: array of byte, out: ref Sys->FD)
{
	if(sys->write(out, first, len first) != len first)
		return;
	buf := array[Sys->ATOMICIO] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		if(sys->write(out, buf, n) != n)
			break;
}

# Transfer-Encoding: chunked, decoded into a pipe
Rd: adt {
	fd:	ref Sys->FD;
	buf:	array of byte;
	p, n:	int;

	getc:	fn(r: self ref Rd): int;
};

Rd.getc(r: self ref Rd): int
{
	if(r.p == r.n){
		r.n = sys->read(r.fd, r.buf, len r.buf);
		r.p = 0;
		if(r.n <= 0){
			r.n = 0;
			return -1;
		}
	}
	return int r.buf[r.p++];
}

dechunk(fd: ref Sys->FD, first: array of byte): ref Sys->FD
{
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		return nil;
	n := Sys->ATOMICIO;
	if(len first > n)
		n = len first;
	r := ref Rd(fd, array[n] of byte, 0, 0);
	r.buf[0:] = first;
	r.n = len first;
	spawn chunker(r, p[1]);
	return p[0];
}

chunker(r: ref Rd, out: ref Sys->FD)
{
	out1 := array[Sys->ATOMICIO] of byte;
	for(;;){
		# size line: hex, maybe ";ext", CRLF
		size := 0;
		digits := 0;
		c: int;
		for(;;){
			c = r.getc();
			if(c >= '0' && c <= '9')
				size = size*16 + c-'0';
			else if(c >= 'a' && c <= 'f')
				size = size*16 + c-'a'+10;
			else if(c >= 'A' && c <= 'F')
				size = size*16 + c-'A'+10;
			else
				break;
			digits++;
		}
		while(c >= 0 && c != '\n')
			c = r.getc();
		if(c < 0 || digits == 0 || size == 0)
			return;
		while(size > 0){
			m := 0;
			while(m < len out1 && size > 0){
				c = r.getc();
				if(c < 0)
					return;
				out1[m++] = byte c;
				size--;
			}
			if(sys->write(out, out1, m) != m)
				return;
		}
		# the CRLF after the data
		while((c = r.getc()) >= 0 && c != '\n')
			;
	}
}

lower(s: string): string
{
	for(i := 0; i < len s; i++)
		if(s[i] >= 'A' && s[i] <= 'Z')
			s[i] += 'a'-'A';
	return s;
}

trim(s: string): string
{
	while(s != nil && (s[0] == ' ' || s[0] == '\t'))
		s = s[1:];
	while(s != nil && (s[len s-1] == ' ' || s[len s-1] == '\t'))
		s = s[0:len s-1];
	return s;
}

contains(s, w: string): int
{
	for(i := 0; i+len w <= len s; i++)
		if(s[i:i+len w] == w)
			return 1;
	return 0;
}
