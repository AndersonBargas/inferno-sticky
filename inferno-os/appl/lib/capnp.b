implement Capnp;

# Cap'n Proto wire format: see module/capnp.m.

include "sys.m";
	sys: Sys;
include "capnp.m";

MAXSEGS: con 64;
MAXWORDS: con 1<<20;	# 8 MB: refuses anything larger
MAXDEPTH: con 4;	# far pointer hops (never more than 2 in a valid message)

init()
{
	sys = load Sys Sys->PATH;
}

g32(a: array of byte, o: int): int
{
	return int a[o] | (int a[o+1]<<8) | (int a[o+2]<<16) | (int a[o+3]<<24);
}

p32(a: array of byte, o: int, v: int)
{
	a[o] = byte v;
	a[o+1] = byte (v>>8);
	a[o+2] = byte (v>>16);
	a[o+3] = byte (v>>24);
}

parse(a: array of byte): (ref Msg, int, string)
{
	if(len a < 8)
		return (nil, 0, nil);
	nseg := g32(a, 0) + 1;
	if(nseg <= 0 || nseg > MAXSEGS)
		return (nil, 0, "capnp: bad segment count");
	hdr := 4 + 4*nseg;
	if(hdr % 8)
		hdr += 4;
	if(len a < hdr)
		return (nil, 0, nil);
	total := hdr;
	sizes := array[nseg] of int;
	for(i := 0; i < nseg; i++){
		sizes[i] = g32(a, 4+4*i);
		if(sizes[i] < 0 || sizes[i] > MAXWORDS)
			return (nil, 0, "capnp: segment too large");
		total += 8*sizes[i];
		if(total > 8*MAXWORDS)
			return (nil, 0, "capnp: message too large");
	}
	if(len a < total)
		return (nil, 0, nil);
	m := ref Msg(array[nseg] of array of byte);
	o := hdr;
	for(i = 0; i < nseg; i++){
		# a copy: callers reuse their buffer
		m.segs[i] = array[8*sizes[i]] of byte;
		m.segs[i][0:] = a[o:o+8*sizes[i]];
		o += 8*sizes[i];
	}
	return (m, total, nil);
}

readn(fd: ref Sys->FD, a: array of byte): int
{
	o := 0;
	while(o < len a){
		n := sys->read(fd, a[o:], len a - o);
		if(n <= 0)
			return o;
		o += n;
	}
	return o;
}

readmsg(fd: ref Sys->FD): (ref Msg, string)
{
	h := array[8] of byte;
	n := readn(fd, h);
	if(n == 0)
		return (nil, nil);
	if(n != 8)
		return (nil, "capnp: short header");
	nseg := g32(h, 0) + 1;
	if(nseg <= 0 || nseg > MAXSEGS)
		return (nil, "capnp: bad segment count");
	hdr := 4 + 4*nseg;
	if(hdr % 8)
		hdr += 4;
	a := array[hdr] of byte;
	a[0:] = h;
	if(hdr > 8 && readn(fd, a[8:]) != hdr-8)
		return (nil, "capnp: short header");
	total := 0;
	for(i := 0; i < nseg; i++){
		w := g32(a, 4+4*i);
		if(w < 0 || w > MAXWORDS || total + 8*w > 8*MAXWORDS)
			return (nil, "capnp: message too large");
		total += 8*w;
	}
	b := array[hdr+total] of byte;
	b[0:] = a;
	if(readn(fd, b[hdr:]) != total)
		return (nil, "capnp: short message");
	(m, nil, err) := parse(b);
	return (m, err);
}

# A resolved pointer: kind 0 struct, 1 list, 3 capability, -1 null/bad.
# For a struct: (seg, target byte offset, dwords, nptrs); for a list:
# (seg, target, esz, count).  Capability: idx in a.
Ref: adt {
	kind:	int;
	seg:	int;
	off:	int;
	a:	int;
	b:	int;
};

resolve(m: ref Msg, seg, poff: int): Ref
{
	for(depth := 0; depth < MAXDEPTH; depth++){
		if(seg < 0 || seg >= len m.segs || poff < 0 || poff+8 > len m.segs[seg])
			return Ref(-1, 0, 0, 0, 0);
		s := m.segs[seg];
		lo := g32(s, poff);
		hi := g32(s, poff+4);
		if(lo == 0 && hi == 0)
			return Ref(-1, 0, 0, 0, 0);
		case lo & 3 {
		0 or 1 =>
			t := poff + 8 + 8*(lo>>2);	# >> keeps the sign
			if(lo & 3)
				return Ref(1, seg, t, hi & 7, (hi>>3) & 16r1FFFFFFF);
			return Ref(0, seg, t, hi & 16rFFFF, (hi>>16) & 16rFFFF);
		2 =>
			landing := 8*((lo>>3) & 16r1FFFFFFF);
			if(lo & 4){
				# double far: landing pad is a far pointer to the
				# content plus a tag that describes it
				if(hi < 0 || hi >= len m.segs || landing+16 > len m.segs[hi])
					return Ref(-1, 0, 0, 0, 0);
				ls := m.segs[hi];
				flo := g32(ls, landing);
				cseg := g32(ls, landing+4);
				tlo := g32(ls, landing+8);
				thi := g32(ls, landing+12);
				t := 8*((flo>>3) & 16r1FFFFFFF);
				if(tlo & 3)
					return Ref(1, cseg, t, thi & 7, (thi>>3) & 16r1FFFFFFF);
				return Ref(0, cseg, t, thi & 16rFFFF, (thi>>16) & 16rFFFF);
			}
			seg = hi;
			poff = landing;
		3 =>
			if(lo == 3)
				return Ref(3, 0, 0, hi, 0);
			return Ref(-1, 0, 0, 0, 0);
		}
	}
	return Ref(-1, 0, 0, 0, 0);
}

Msg.root(m: self ref Msg): (ref Struct, string)
{
	if(len m.segs == 0 || len m.segs[0] < 8)
		return (nil, "capnp: empty message");
	r := resolve(m, 0, 0);
	if(r.kind != 0)
		return (nil, "capnp: root is not a struct");
	s := mkstruct(m, r);
	if(s == nil)
		return (nil, "capnp: root out of bounds");
	return (s, nil);
}

mkstruct(m: ref Msg, r: Ref): ref Struct
{
	if(r.kind != 0)
		return nil;
	if(r.off < 0 || r.off + 8*(r.a+r.b) > len m.segs[r.seg])
		return nil;
	return ref Struct(m, r.seg, r.off, r.a, r.off + 8*r.a, r.b);
}

Struct.u8(s: self ref Struct, off: int): int
{
	if(off+1 > 8*s.dwords)
		return 0;
	return int s.m.segs[s.seg][s.data+off];
}

Struct.u16(s: self ref Struct, off: int): int
{
	if(off+2 > 8*s.dwords)
		return 0;
	a := s.m.segs[s.seg];
	o := s.data+off;
	return int a[o] | (int a[o+1]<<8);
}

Struct.u32(s: self ref Struct, off: int): int
{
	if(off+4 > 8*s.dwords)
		return 0;
	return g32(s.m.segs[s.seg], s.data+off);
}

Struct.u64(s: self ref Struct, off: int): big
{
	if(off+8 > 8*s.dwords)
		return big 0;
	a := s.m.segs[s.seg];
	o := s.data+off;
	return (big g32(a, o) & big 16rFFFFFFFF) | (big g32(a, o+4) << 32);
}

Struct.bit(s: self ref Struct, n: int): int
{
	if(n/8 >= 8*s.dwords)
		return 0;
	return (int s.m.segs[s.seg][s.data+n/8] >> (n%8)) & 1;
}

Struct.isnull(s: self ref Struct, i: int): int
{
	if(i >= s.nptrs)
		return 1;
	a := s.m.segs[s.seg];
	o := s.ptrs + 8*i;
	return g32(a, o) == 0 && g32(a, o+4) == 0;
}

Struct.ptr(s: self ref Struct, i: int): ref Struct
{
	if(i >= s.nptrs)
		return nil;
	return mkstruct(s.m, resolve(s.m, s.seg, s.ptrs + 8*i));
}

Struct.cap(s: self ref Struct, i: int): int
{
	if(i >= s.nptrs)
		return -1;
	r := resolve(s.m, s.seg, s.ptrs + 8*i);
	if(r.kind != 3)
		return -1;
	return r.a;
}

Struct.lst(s: self ref Struct, i: int): ref List
{
	if(i >= s.nptrs)
		return nil;
	r := resolve(s.m, s.seg, s.ptrs + 8*i);
	if(r.kind != 1)
		return nil;
	sl := len s.m.segs[r.seg];
	case r.a {
	Ecomposite =>
		if(r.off < 0 || r.off + 8 + 8*r.b > sl)
			return nil;
		a := s.m.segs[r.seg];
		tlo := g32(a, r.off);
		thi := g32(a, r.off+4);
		n := (tlo>>2) & 16r3FFFFFFF;
		dw := thi & 16rFFFF;
		np := (thi>>16) & 16rFFFF;
		if((dw+np)*n > r.b)
			return nil;
		return ref List(s.m, r.seg, r.off+8, n, Ecomposite, dw, np);
	* =>
		bits := array[] of {0, 1, 8, 16, 32, 64, 64};
		nbytes := (bits[r.a]*r.b + 7)/8;
		if(r.off < 0 || r.off + nbytes > sl)
			return nil;
		dw := 0;
		np := 0;
		if(r.a == Eptr)
			np = 1;
		else if(r.a >= Ebyte)
			dw = 1;	# used only for the stride of struct-like reads
		return ref List(s.m, r.seg, r.off, r.b, r.a, dw, np);
	}
}

Struct.text(s: self ref Struct, i: int): string
{
	l := s.lst(i);
	if(l == nil)
		return nil;
	b := l.bytes();
	n := len b;
	if(n > 0 && b[n-1] == byte 0)
		n--;
	return string b[0:n];
}

Struct.data_(s: self ref Struct, i: int): array of byte
{
	l := s.lst(i);
	if(l == nil)
		return nil;
	b := l.bytes();
	c := array[len b] of byte;
	c[0:] = b;
	return c;
}

List.bytes(l: self ref List): array of byte
{
	if(l.esz != Ebyte)
		return nil;
	return l.m.segs[l.seg][l.off:l.off+l.n];
}

List.elem(l: self ref List, i: int): ref Struct
{
	if(i < 0 || i >= l.n)
		return nil;
	case l.esz {
	Ecomposite =>
		o := l.off + 8*(l.dwords+l.nptrs)*i;
		return ref Struct(l.m, l.seg, o, l.dwords, o + 8*l.dwords, l.nptrs);
	Eptr =>
		return mkstruct(l.m, resolve(l.m, l.seg, l.off + 8*i));
	}
	return nil;
}

List.text(l: self ref List, i: int): string
{
	if(l.esz != Eptr || i < 0 || i >= l.n)
		return nil;
	r := resolve(l.m, l.seg, l.off + 8*i);
	if(r.kind != 1 || r.a != Ebyte || r.off + r.b > len l.m.segs[r.seg])
		return nil;
	b := l.m.segs[r.seg][r.off:r.off+r.b];
	n := len b;
	if(n > 0 && b[n-1] == byte 0)
		n--;
	return string b[0:n];
}

#
# building
#

Builder.new(): ref Builder
{
	b := ref Builder(array[256] of {* => byte 0}, 8);	# word 0: the root pointer
	return b;
}

Builder.alloc(b: self ref Builder, words: int): int
{
	need := b.n + 8*words;
	if(need > len b.buf){
		sz := 2*len b.buf;
		while(sz < need)
			sz *= 2;
		nb := array[sz] of {* => byte 0};
		nb[0:] = b.buf[0:b.n];
		b.buf = nb;
	}
	o := b.n;
	b.n = need;
	return o;
}

# a struct or list pointer at byte poff to target at byte t
setptrword(b: ref Builder, poff, t, kind, hi: int)
{
	p32(b.buf, poff, (((t - poff - 8)/8) << 2) | kind);
	p32(b.buf, poff+4, hi);
}

Builder.root(b: self ref Builder, dwords, nptrs: int): ref BStruct
{
	o := b.alloc(dwords+nptrs);
	setptrword(b, 0, o, 0, dwords | (nptrs<<16));
	return ref BStruct(b, o, dwords, o+8*dwords, nptrs);
}

Builder.bytes(b: self ref Builder): array of byte
{
	words := b.n/8;
	a := array[8 + b.n] of byte;
	p32(a, 0, 0);
	p32(a, 4, words);
	a[8:] = b.buf[0:b.n];
	return a;
}

BStruct.setu8(s: self ref BStruct, off, v: int)
{
	s.b.buf[s.data+off] = byte v;
}

BStruct.setu16(s: self ref BStruct, off, v: int)
{
	s.b.buf[s.data+off] = byte v;
	s.b.buf[s.data+off+1] = byte (v>>8);
}

BStruct.setu32(s: self ref BStruct, off, v: int)
{
	p32(s.b.buf, s.data+off, v);
}

BStruct.setu64(s: self ref BStruct, off: int, v: big)
{
	p32(s.b.buf, s.data+off, int v);
	p32(s.b.buf, s.data+off+4, int (v>>32));
}

BStruct.setbit(s: self ref BStruct, n, v: int)
{
	o := s.data + n/8;
	m := byte (1 << (n%8));
	if(v)
		s.b.buf[o] |= m;
	else
		s.b.buf[o] &= ~m;
}

BStruct.newstruct(s: self ref BStruct, i, dwords, nptrs: int): ref BStruct
{
	o := s.b.alloc(dwords+nptrs);
	setptrword(s.b, s.ptrs+8*i, o, 0, dwords | (nptrs<<16));
	return ref BStruct(s.b, o, dwords, o+8*dwords, nptrs);
}

BStruct.setptr(s: self ref BStruct, i: int, t: ref BStruct)
{
	setptrword(s.b, s.ptrs+8*i, t.data, 0, t.dwords | (t.nptrs<<16));
}

BStruct.newlist(s: self ref BStruct, i, n, dwords, nptrs: int): array of ref BStruct
{
	per := dwords+nptrs;
	o := s.b.alloc(1 + n*per);
	setptrword(s.b, s.ptrs+8*i, o, 1, Ecomposite | ((n*per)<<3));
	p32(s.b.buf, o, n<<2);
	p32(s.b.buf, o+4, dwords | (nptrs<<16));
	r := array[n] of ref BStruct;
	for(k := 0; k < n; k++){
		e := o + 8 + 8*per*k;
		r[k] = ref BStruct(s.b, e, dwords, e+8*dwords, nptrs);
	}
	return r;
}

bytelist(b: ref Builder, poff: int, d: array of byte, nul: int)
{
	n := len d + nul;
	o := b.alloc((n+7)/8);
	b.buf[o:] = d;
	setptrword(b, poff, o, 1, Ebyte | (n<<3));
}

BStruct.settext(s: self ref BStruct, i: int, t: string)
{
	if(t == nil)
		return;
	bytelist(s.b, s.ptrs+8*i, array of byte t, 1);
}

BStruct.setdata(s: self ref BStruct, i: int, d: array of byte)
{
	if(d == nil)
		return;
	bytelist(s.b, s.ptrs+8*i, d, 0);
}

BStruct.settextlist(s: self ref BStruct, i: int, l: list of string)
{
	n := len l;
	o := s.b.alloc(n);
	setptrword(s.b, s.ptrs+8*i, o, 1, Eptr | (n<<3));
	for(k := 0; l != nil; l = tl l)
		bytelist(s.b, o + 8*k++, array of byte hd l, 1);
}

BStruct.setcap(s: self ref BStruct, i, idx: int)
{
	p32(s.b.buf, s.ptrs+8*i, 3);
	p32(s.b.buf, s.ptrs+8*i+4, idx);
}
