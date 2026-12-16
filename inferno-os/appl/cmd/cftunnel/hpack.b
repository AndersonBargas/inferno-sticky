implement Hpack;

# HPACK (RFC 7541): the header compression of HTTP/2.  The decoder keeps
# the dynamic table; the encoder sends literals without indexing (always
# valid, and the responses are small).

include "sys.m";
	sys: Sys;
include "hpack.m";

Ent: adt {
	name:	string;
	val:	string;
};

static := array[] of {
	Ent(nil, nil),
	Ent(":authority", nil),
	Ent(":method", "GET"),
	Ent(":method", "POST"),
	Ent(":path", "/"),
	Ent(":path", "/index.html"),
	Ent(":scheme", "http"),
	Ent(":scheme", "https"),
	Ent(":status", "200"),
	Ent(":status", "204"),
	Ent(":status", "206"),
	Ent(":status", "304"),
	Ent(":status", "400"),
	Ent(":status", "404"),
	Ent(":status", "500"),
	Ent("accept-charset", nil),
	Ent("accept-encoding", "gzip, deflate"),
	Ent("accept-language", nil),
	Ent("accept-ranges", nil),
	Ent("accept", nil),
	Ent("access-control-allow-origin", nil),
	Ent("age", nil),
	Ent("allow", nil),
	Ent("authorization", nil),
	Ent("cache-control", nil),
	Ent("content-disposition", nil),
	Ent("content-encoding", nil),
	Ent("content-language", nil),
	Ent("content-length", nil),
	Ent("content-location", nil),
	Ent("content-range", nil),
	Ent("content-type", nil),
	Ent("cookie", nil),
	Ent("date", nil),
	Ent("etag", nil),
	Ent("expect", nil),
	Ent("expires", nil),
	Ent("from", nil),
	Ent("host", nil),
	Ent("if-match", nil),
	Ent("if-modified-since", nil),
	Ent("if-none-match", nil),
	Ent("if-range", nil),
	Ent("if-unmodified-since", nil),
	Ent("last-modified", nil),
	Ent("link", nil),
	Ent("location", nil),
	Ent("max-forwards", nil),
	Ent("proxy-authenticate", nil),
	Ent("proxy-authorization", nil),
	Ent("range", nil),
	Ent("referer", nil),
	Ent("refresh", nil),
	Ent("retry-after", nil),
	Ent("server", nil),
	Ent("set-cookie", nil),
	Ent("strict-transport-security", nil),
	Ent("transfer-encoding", nil),
	Ent("user-agent", nil),
	Ent("vary", nil),
	Ent("via", nil),
	Ent("www-authenticate", nil),
};

hcodes := array[] of {
16r1ff8,16r7fffd8,16rfffffe2,16rfffffe3,16rfffffe4,16rfffffe5,16rfffffe6,16rfffffe7,
16rfffffe8,16rffffea,16r3ffffffc,16rfffffe9,16rfffffea,16r3ffffffd,16rfffffeb,16rfffffec,
16rfffffed,16rfffffee,16rfffffef,16rffffff0,16rffffff1,16rffffff2,16r3ffffffe,16rffffff3,
16rffffff4,16rffffff5,16rffffff6,16rffffff7,16rffffff8,16rffffff9,16rffffffa,16rffffffb,
16r14,16r3f8,16r3f9,16rffa,16r1ff9,16r15,16rf8,16r7fa,
16r3fa,16r3fb,16rf9,16r7fb,16rfa,16r16,16r17,16r18,
16r0,16r1,16r2,16r19,16r1a,16r1b,16r1c,16r1d,
16r1e,16r1f,16r5c,16rfb,16r7ffc,16r20,16rffb,16r3fc,
16r1ffa,16r21,16r5d,16r5e,16r5f,16r60,16r61,16r62,
16r63,16r64,16r65,16r66,16r67,16r68,16r69,16r6a,
16r6b,16r6c,16r6d,16r6e,16r6f,16r70,16r71,16r72,
16rfc,16r73,16rfd,16r1ffb,16r7fff0,16r1ffc,16r3ffc,16r22,
16r7ffd,16r3,16r23,16r4,16r24,16r5,16r25,16r26,
16r27,16r6,16r74,16r75,16r28,16r29,16r2a,16r7,
16r2b,16r76,16r2c,16r8,16r9,16r2d,16r77,16r78,
16r79,16r7a,16r7b,16r7ffe,16r7fc,16r3ffd,16r1ffd,16rffffffc,
16rfffe6,16r3fffd2,16rfffe7,16rfffe8,16r3fffd3,16r3fffd4,16r3fffd5,16r7fffd9,
16r3fffd6,16r7fffda,16r7fffdb,16r7fffdc,16r7fffdd,16r7fffde,16rffffeb,16r7fffdf,
16rffffec,16rffffed,16r3fffd7,16r7fffe0,16rffffee,16r7fffe1,16r7fffe2,16r7fffe3,
16r7fffe4,16r1fffdc,16r3fffd8,16r7fffe5,16r3fffd9,16r7fffe6,16r7fffe7,16rffffef,
16r3fffda,16r1fffdd,16rfffe9,16r3fffdb,16r3fffdc,16r7fffe8,16r7fffe9,16r1fffde,
16r7fffea,16r3fffdd,16r3fffde,16rfffff0,16r1fffdf,16r3fffdf,16r7fffeb,16r7fffec,
16r1fffe0,16r1fffe1,16r3fffe0,16r1fffe2,16r7fffed,16r3fffe1,16r7fffee,16r7fffef,
16rfffea,16r3fffe2,16r3fffe3,16r3fffe4,16r7ffff0,16r3fffe5,16r3fffe6,16r7ffff1,
16r3ffffe0,16r3ffffe1,16rfffeb,16r7fff1,16r3fffe7,16r7ffff2,16r3fffe8,16r1ffffec,
16r3ffffe2,16r3ffffe3,16r3ffffe4,16r7ffffde,16r7ffffdf,16r3ffffe5,16rfffff1,16r1ffffed,
16r7fff2,16r1fffe3,16r3ffffe6,16r7ffffe0,16r7ffffe1,16r3ffffe7,16r7ffffe2,16rfffff2,
16r1fffe4,16r1fffe5,16r3ffffe8,16r3ffffe9,16rffffffd,16r7ffffe3,16r7ffffe4,16r7ffffe5,
16rfffec,16rfffff3,16rfffed,16r1fffe6,16r3fffe9,16r1fffe7,16r1fffe8,16r7ffff3,
16r3fffea,16r3fffeb,16r1ffffee,16r1ffffef,16rfffff4,16rfffff5,16r3ffffea,16r7ffff4,
16r3ffffeb,16r7ffffe6,16r3ffffec,16r3ffffed,16r7ffffe7,16r7ffffe8,16r7ffffe9,16r7ffffea,
16r7ffffeb,16rffffffe,16r7ffffec,16r7ffffed,16r7ffffee,16r7ffffef,16r7fffff0,16r3ffffee,
};
hlens := array[] of {
13,23,28,28,28,28,28,28,28,24,30,28,28,30,28,28,
28,28,28,28,28,28,30,28,28,28,28,28,28,28,28,28,
6,10,10,12,13,6,8,11,10,10,8,11,8,6,6,6,
5,5,5,6,6,6,6,6,6,6,7,8,15,6,12,10,
13,6,7,7,7,7,7,7,7,7,7,7,7,7,7,7,
7,7,7,7,7,7,7,7,8,7,8,13,19,13,14,6,
15,5,6,5,6,5,6,6,6,5,7,7,6,6,6,5,
6,7,6,5,5,6,7,7,7,7,7,15,11,14,13,28,
20,22,20,20,22,22,22,23,22,23,23,23,23,23,24,23,
24,24,22,23,24,23,23,23,23,21,22,23,22,23,23,24,
22,21,20,22,22,23,23,21,23,22,22,24,21,22,23,23,
21,21,22,21,23,22,23,23,20,22,22,22,23,22,22,23,
26,26,20,19,22,23,22,25,26,26,26,27,27,26,24,25,
19,21,26,27,27,26,27,24,21,21,26,26,28,27,27,27,
20,24,20,21,22,21,21,23,22,22,25,25,24,24,26,23,
26,27,26,26,27,27,27,27,27,28,27,27,27,27,27,26,
};

# Huffman decoding trie: node i has children kid[2i], kid[2i+1]; a value
# >= 0 is a node, < 0 is -(sym+1).
kid: array of int;

init()
{
	sys = load Sys Sys->PATH;
	kid = array[2*600] of {* => 0};
	nn := 1;
	for(sym := 0; sym < 256; sym++){
		c := hcodes[sym];
		l := hlens[sym];
		node := 0;
		for(i := l-1; i >= 0; i--){
			b := (c >> i) & 1;
			if(i == 0){
				kid[2*node+b] = -(sym+1);
				break;
			}
			nx := kid[2*node+b];
			if(nx == 0){
				nx = nn++;
				kid[2*node+b] = nx;
			}
			node = nx;
		}
	}
}

huffdec(a: array of byte): (string, string)
{
	out := array[len a * 2] of byte;
	o := 0;
	node := 0;
	depth := 0;
	ones := 1;
	for(i := 0; i < len a; i++){
		for(j := 7; j >= 0; j--){
			b := (int a[i] >> j) & 1;
			nx := kid[2*node+b];
			depth++;
			ones &= b;
			if(nx < 0){
				out[o++] = byte (-nx - 1);
				node = 0;
				depth = 0;
				ones = 1;
			}else if(nx == 0)
				return (nil, "hpack: bad huffman code");
			else
				node = nx;
		}
	}
	# padding: fewer than 8 bits, all ones (the EOS prefix)
	if(depth > 7 || !ones)
		return (nil, "hpack: bad huffman padding");
	return (string out[0:o], nil);
}

Decoder.new(cap: int): ref Decoder
{
	return ref Decoder(array[16] of string, array[16] of string, 0, 0, cap, cap);
}

# integer with an n-bit prefix at a[o]; returns (value, next offset)
getint(a: array of byte, o, n: int): (int, int)
{
	if(o >= len a)
		return (-1, o);
	m := (1<<n) - 1;
	v := int a[o++] & m;
	if(v < m)
		return (v, o);
	shift := 0;
	for(;;){
		if(o >= len a || shift > 21)
			return (-1, o);
		b := int a[o++];
		v += (b & 16r7F) << shift;
		shift += 7;
		if((b & 16r80) == 0)
			return (v, o);
	}
}

getstr(a: array of byte, o: int): (string, int, string)
{
	if(o >= len a)
		return (nil, o, "hpack: truncated");
	h := int a[o] & 16r80;
	(n, p) := getint(a, o, 7);
	if(n < 0 || p+n > len a)
		return (nil, o, "hpack: bad string length");
	if(h){
		(s, err) := huffdec(a[p:p+n]);
		return (s, p+n, err);
	}
	return (string a[p:p+n], p+n, nil);
}

Decoder.get(d: self ref Decoder, i: int): (string, string, string)
{
	if(i <= 0)
		return (nil, nil, "hpack: index 0");
	if(i < len static)
		return (static[i].name, static[i].val, nil);
	i -= len static;
	if(i >= d.n)
		return (nil, nil, "hpack: index out of range");
	return (d.names[i], d.vals[i], nil);
}

entsize(n, v: string): int
{
	return len array of byte n + len array of byte v + 32;
}

Decoder.evict(d: self ref Decoder, max: int)
{
	while(d.n > 0 && d.size > max){
		d.n--;
		d.size -= entsize(d.names[d.n], d.vals[d.n]);
		d.names[d.n] = nil;
		d.vals[d.n] = nil;
	}
}

Decoder.add(d: self ref Decoder, n, v: string)
{
	sz := entsize(n, v);
	d.evict(d.max - sz);
	if(sz > d.max)
		return;
	if(d.n == len d.names){
		nn := array[2*d.n] of string;
		nv := array[2*d.n] of string;
		nn[0:] = d.names;
		nv[0:] = d.vals;
		d.names = nn;
		d.vals = nv;
	}
	d.names[1:] = d.names[0:d.n];
	d.vals[1:] = d.vals[0:d.n];
	d.names[0] = n;
	d.vals[0] = v;
	d.n++;
	d.size += sz;
}

Decoder.decode(d: self ref Decoder, a: array of byte): (list of (string, string), string)
{
	r: list of (string, string);
	o := 0;
	err: string;
	while(o < len a){
		b := int a[o];
		name, val: string;
		idx: int;
		if(b & 16r80){
			(idx, o) = getint(a, o, 7);
			(name, val, err) = d.get(idx);
			if(err != nil)
				return (nil, err);
			r = (name, val) :: r;
			continue;
		}
		if((b & 16rE0) == 16r20){
			(idx, o) = getint(a, o, 5);
			if(idx < 0 || idx > d.cap)
				return (nil, "hpack: table size above the limit");
			d.max = idx;
			d.evict(idx);
			continue;
		}
		prefix := 4;
		if(b & 16r40)
			prefix = 6;
		(idx, o) = getint(a, o, prefix);
		if(idx < 0)
			return (nil, "hpack: bad index");
		if(idx == 0)
			(name, o, err) = getstr(a, o);
		else
			(name, nil, err) = d.get(idx);
		if(err != nil)
			return (nil, err);
		(val, o, err) = getstr(a, o);
		if(err != nil)
			return (nil, err);
		if(prefix == 6)
			d.add(name, val);
		r = (name, val) :: r;
	}
	# back in order
	h: list of (string, string);
	for(; r != nil; r = tl r)
		h = hd r :: h;
	return (h, nil);
}

putint(a: array of byte, o, n, first, v: int): int
{
	m := (1<<n) - 1;
	if(v < m){
		a[o++] = byte (first | v);
		return o;
	}
	a[o++] = byte (first | m);
	v -= m;
	while(v >= 128){
		a[o++] = byte (16r80 | (v & 16r7F));
		v >>= 7;
	}
	a[o++] = byte v;
	return o;
}

encode(h: list of (string, string)): array of byte
{
	n := 0;
	for(l := h; l != nil; l = tl l){
		(k, v) := hd l;
		n += 12 + len array of byte k + len array of byte v;
	}
	a := array[n] of byte;
	o := 0;
	for(l = h; l != nil; l = tl l){
		(k, v) := hd l;
		if(k == ":status" && v == "200"){
			a[o++] = byte 16r88;
			continue;
		}
		kb := array of byte k;
		vb := array of byte v;
		if(k == ":status")
			o = putint(a, o, 4, 0, 8);
		else{
			a[o++] = byte 0;
			o = putint(a, o, 7, 0, len kb);
			a[o:] = kb;
			o += len kb;
		}
		o = putint(a, o, 7, 0, len vb);
		a[o:] = vb;
		o += len vb;
	}
	return a[0:o];
}
