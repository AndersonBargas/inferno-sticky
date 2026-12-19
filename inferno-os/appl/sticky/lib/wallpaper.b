implement Wallpaper;

#
# The desktop's picture (module/wallpaper.m): find, read, scale and
# quantise a picture for the wm's background.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Image, Rect: import draw;

include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;

include "imagefile.m";
	Rawimage: import RImagefile;

include "filter.m";

include "readdir.m";
	readdir: Readdir;

include "sysset.m";
	sysset: Sysset;

include "wallpaper.m";

Dirs := array[] of {"/lib/wallpapers", "/data/wallpapers", "/n/sd/wallpapers"};

init()
{
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	readdir = load Readdir Readdir->PATH;
	sysset = load Sysset Sysset->PATH;
	if(sysset != nil)
		sysset->init();
}

pictures(): array of ref Pic
{
	l: list of ref Pic;
	for(i := 0; i < len Dirs; i++){
		if(readdir == nil)
			break;
		(d, n) := readdir->init(Dirs[i], Readdir->NAME);
		for(j := 0; j < n; j++)
			if(kind(d[j].name) != nil)
				l = ref Pic(Dirs[i]+"/"+d[j].name, label(d[j].name)) :: l;
	}
	a := array[len l] of ref Pic;
	for(i = len a - 1; i >= 0; i--){
		a[i] = hd l;
		l = tl l;
	}
	return a;
}

# wallpaper= in /data/config, nil none
saved(): string
{
	if(sysset == nil)
		return nil;
	return sysset->get("wallpaper");
}

# nil path: no picture
save(path: string): string
{
	if(sysset == nil)
		return "cannot load "+Sysset->PATH;
	if(path == nil)
		dropcache();
	return sysset->set("wallpaper", path);
}

label(path: string): string
{
	for(i := len path - 1; i >= 0; i--)
		if(path[i] == '/'){
			path = path[i+1:];
			break;
		}
	for(i = len path - 1; i > 0; i--)
		if(path[i] == '.'){
			path = path[0:i];
			break;
		}
	s := "";
	for(i = 0; i < len path; i++){
		c := path[i];
		if(c == '_' || c == '-')
			c = ' ';
		s[len s] = c;
	}
	return s;
}

# "png", "jpg", "gif", "bit", or nil for a file that is not a picture
kind(name: string): string
{
	n := len name;
	for(i := n - 1; i > 0; i--)
		if(name[i] == '.')
			break;
	if(i <= 0)
		return nil;
	s := "";
	for(j := i + 1; j < n; j++){
		c := name[j];
		if(c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
		s[len s] = c;
	}
	case s {
	"png" or "gif" or "bit" =>
		return s;
	"jpg" or "jpeg" =>
		return "jpg";
	}
	return nil;
}

#
# Reading a picture.  A desktop picture is made once and kept: the
# result, 2 bits a pixel, is written to Cachefile with the key of what it
# was made from (Cachekey: the path, the file's time and size, the
# screen), and while the key holds, the next boot or a wm restart just
# opens that file (Display.open, in C, a few ms and no Dis heap) instead
# of decoding the picture again.  This is what Android and the desktops
# do with a wallpaper: decode it once at the screen's size and keep that.
#
# When it has to be decoded, a PNG (all the system's pictures) is decoded
# a row at a time and each row goes straight into the scaler (Scaler),
# which keeps only the screen-sized result: the memory is the result (W×H
# / 4 bytes) and a few rows, whatever the size of the picture.  The old
# way held the whole picture once or twice over (~1 MB for an 800×480
# grey PNG, ~4 MB for a 1 megapixel colour one), and the pools never give
# memory back, so it stayed reserved even after the decode.  JPEG, GIF,
# an interlaced PNG and .bit go through the stock readers, which still
# hold the picture, but no longer a grey copy of it as well.
#
Cachefile:	con "/data/wallpaper.bit";
Cachekey:	con "/data/wallpaper.key";

read(d: ref Display, path: string, r: Rect): (ref Image, string)
{
	k := cachekey(path, r);
	if(k != nil && readfile(Cachekey) == k){
		im := d.open(Cachefile);
		if(im != nil && im.r.eq(r))
			return (im, nil);
	}
	img: ref Image;
	err: string;
	{
		(img, err) = load0(d, path, r);
	}exception e{
	"*" =>
		return (nil, "cannot read the picture: "+e);
	}
	if(img != nil && k != nil)
		writecache(d, img, k);
	return (img, err);
}

cachekey(path: string, r: Rect): string
{
	(ok, dir) := sys->stat(path);
	if(ok < 0)
		return nil;
	return sys->sprint("v1 %q %ud %bd %d %d %d %d\n", path, dir.mtime, dir.length,
		r.min.x, r.min.y, r.max.x, r.max.y);
}

# the key goes last: a cache cut short by a reset has no key and is not used
writecache(d: ref Display, img: ref Image, k: string)
{
	sys->remove(Cachekey);
	fd := sys->create(Cachefile, Sys->OWRITE, 8r644);
	if(fd == nil)
		return;
	if(d.writeimage(fd, img) < 0){
		fd = nil;
		sys->remove(Cachefile);
		return;
	}
	fd = nil;
	fd = sys->create(Cachekey, Sys->OWRITE, 8r644);
	if(fd != nil){
		b := array of byte k;
		sys->write(fd, b, len b);
	}
}

dropcache()
{
	sys->remove(Cachekey);
	sys->remove(Cachefile);
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

load0(d: ref Display, path: string, r: Rect): (ref Image, string)
{
	k := kind(path);
	if(k == nil)
		return (nil, "not a picture");
	if(r.dx() <= 0 || r.dy() <= 0)
		return (nil, "no screen");
	sc: ref Scaler;
	err: string;
	case k {
	"bit" =>
		(sc, err) = readbit(d, path, r);
	"png" =>
		(sc, err) = readpng(path, r);
		if(err == "interlaced")
			(sc, err) = readstock(path, k, r);
	* =>
		(dw, dh, e) := size(path, k);
		if(e != nil)
			return (nil, e);
		if(dw*dh > Maxpixels)
			return (nil, sys->sprint("too big (%d×%d): make it smaller first", dw, dh));
		(sc, err) = readstock(path, k, r);
	}
	if(err != nil)
		return (nil, err);
	sc.finish();
	img := d.newimage(r, Draw->GREY2, 0, Draw->White);
	if(img == nil)
		return (nil, sys->sprint("no memory: %r"));
	img.writepixels(r, sc.out);
	return (img, nil);
}

# an Inferno image file, a row at a time through a one-row GREY8 image
readbit(d: ref Display, path: string, r: Rect): (ref Scaler, string)
{
	im := d.open(path);
	if(im == nil)
		return (nil, sys->sprint("cannot open: %r"));
	w := im.r.dx();
	h := im.r.dy();
	if(w*h > Maxpixels)
		return (nil, "too big");
	row := d.newimage(Rect((0, 0), (w, 1)), Draw->GREY8, 0, Draw->White);
	if(row == nil)
		return (nil, sys->sprint("no memory: %r"));
	sc := Scaler.new(w, h, r.dx(), r.dy());
	buf := array[w] of byte;
	for(y := 0; y < h; y++){
		if(!sc.wants(y))
			continue;
		row.draw(row.r, im, nil, (im.r.min.x, im.r.min.y+y));
		row.readpixels(row.r, buf);
		sc.feed(y, buf);
	}
	return (sc, nil);
}

# JPEG, GIF, an interlaced PNG: the stock readers, then a row at a time
readstock(path, k: string, r: Rect): (ref Scaler, string)
{
	if(bufio == nil)
		bufio = load Bufio Bufio->PATH;
	if(bufio == nil)
		return (nil, "no bufio");
	p := "";
	case k {
	"png" =>	p = RImagefile->READPNGPATH;
	"jpg" =>	p = RImagefile->READJPGPATH;
	"gif" =>	p = RImagefile->READGIFPATH;
	}
	rd := load RImagefile p;
	if(rd == nil)
		return (nil, sys->sprint("cannot load %s: %r", p));
	rd->init(bufio);
	fd := bufio->open(path, Bufio->OREAD);
	if(fd == nil)
		return (nil, sys->sprint("cannot open: %r"));
	(ri, err) := rd->read(fd);
	fd = nil;
	rd = nil;
	if(ri == nil)
		return (nil, err);
	w := ri.r.dx();
	h := ri.r.dy();
	if(w*h > Maxpixels)
		return (nil, sys->sprint("too big (%d×%d): make it smaller first", w, h));
	sc := Scaler.new(w, h, r.dx(), r.dy());
	buf := array[w] of byte;
	for(y := 0; y < h; y++){
		if(!sc.wants(y))
			continue;
		o := y*w;
		case ri.chandesc {
		RImagefile->CY =>
			buf[0:] = ri.chans[0][o:o+w];
		RImagefile->CRGB =>
			(rc, gc, bc) := (ri.chans[0], ri.chans[1], ri.chans[2]);
			for(x := 0; x < w; x++)
				buf[x] = byte ((299*int rc[o+x] + 587*int gc[o+x] + 114*int bc[o+x]) / 1000);
		RImagefile->CRGB1 =>
			m := ri.cmap;
			c := ri.chans[0];
			for(x := 0; x < w; x++){
				j := 3*int c[o+x];
				if(j + 2 < len m)
					buf[x] = byte ((299*int m[j] + 587*int m[j+1] + 114*int m[j+2]) / 1000);
				else
					buf[x] = byte 255;
			}
		* =>
			return (nil, "unknown colour layout");
		}
		sc.feed(y, buf);
	}
	return (sc, nil);
}

#
# The scaler: rows of luminance of a w×h picture in, the W×H screen out,
# covering it (the middle kept): a box average when the picture is larger,
# the nearest pixel when it is smaller.  Each finished screen row is
# dithered to the panel's 4 tones (quant4) and packed 2 bits a pixel.
#
Scaler: adt {
	w, h, W, H:	int;
	ox, oy, cw, ch:	int;	# the part of the picture kept
	down:	int;		# the picture is larger: average
	sum, cnt:	array of int;	# the screen row being averaged
	cur:	int;		# which one, -1 none
	next:	int;		# nearest: the next screen row to make
	line:	array of byte;	# one screen row of tones
	stride:	int;		# bytes a packed row
	out:	array of byte;	# GREY2, packed

	new:	fn(w, h, W, H: int): ref Scaler;
	wants:	fn(s: self ref Scaler, y: int): int;
	feed:	fn(s: self ref Scaler, y: int, row: array of byte);
	finish:	fn(s: self ref Scaler);
	emit:	fn(s: self ref Scaler, Y: int);
};

Scaler.new(w, h, W, H: int): ref Scaler
{
	s := ref Scaler;
	(s.w, s.h, s.W, s.H) = (w, h, W, H);
	s.cw = w;
	s.ch = h;
	if(w*H > h*W)
		s.cw = h*W/H;
	else
		s.ch = w*H/W;
	if(s.cw < 1)
		s.cw = 1;
	if(s.ch < 1)
		s.ch = 1;
	s.ox = (w - s.cw)/2;
	s.oy = (h - s.ch)/2;
	s.down = s.cw > W;
	if(s.down){
		s.sum = array[W] of {* => 0};
		s.cnt = array[W] of {* => 0};
	}
	s.cur = -1;
	s.next = 0;
	s.line = array[W] of byte;
	s.stride = (2*W + 7)/8;
	s.out = array[s.stride*H] of {* => byte 16rFF};
	return s;
}

# does picture row y count at all
Scaler.wants(s: self ref Scaler, y: int): int
{
	if(y < s.oy || y >= s.oy + s.ch)
		return 0;
	if(s.down)
		return 1;
	return s.next < s.H && s.oy + s.next*s.ch/s.H == y;
}

Scaler.feed(s: self ref Scaler, y: int, row: array of byte)
{
	if(y < s.oy || y >= s.oy + s.ch)
		return;
	(W, cw, ox) := (s.W, s.cw, s.ox);
	if(s.down){
		Y := (y - s.oy)*s.H/s.ch;
		if(Y != s.cur){
			if(s.cur >= 0)
				s.emit(s.cur);
			s.cur = Y;
		}
		(sum, cnt) := (s.sum, s.cnt);
		for(x := 0; x < cw; x++){
			k := x*W/cw;
			sum[k] += int row[ox + x];
			cnt[k]++;
		}
		return;
	}
	# nearest: every screen row whose source is this row
	while(s.next < s.H && s.oy + s.next*s.ch/s.H == y){
		for(x := 0; x < W; x++)
			s.line[x] = row[ox + x*cw/W];
		quant4(s.line, s.next);
		pack(s, s.next);
		s.next++;
	}
}

Scaler.finish(s: self ref Scaler)
{
	if(s.down && s.cur >= 0){
		s.emit(s.cur);
		s.cur = -1;
	}
}

# the averaged row Y: into tones, packed, and the sums cleared
Scaler.emit(s: self ref Scaler, Y: int)
{
	(sum, cnt, line) := (s.sum, s.cnt, s.line);
	for(x := 0; x < s.W; x++){
		v := 255;
		if(cnt[x] > 0)
			v = sum[x]/cnt[x];
		line[x] = byte v;
		sum[x] = 0;
		cnt[x] = 0;
	}
	quant4(line, Y);
	pack(s, Y);
}

# a row of tones (0..3) into GREY2, leftmost pixel in the high bits
pack(s: ref Scaler, Y: int)
{
	o := Y*s.stride;
	line := s.line;
	b := 0;
	for(x := 0; x < s.W; x++){
		b = b<<2 | int line[x];
		if((x & 3) == 3){
			s.out[o++] = byte b;
			b = 0;
		}
	}
	if((n := s.W & 3) != 0)
		s.out[o] = byte (b << (2*(4-n)) | (16rFF >> (2*n)));
}

#
# A PNG, a row at a time: the rows come out of inflate one by one, are
# unfiltered against the one before, turned into luminance and handed to
# the scaler.  Alpha is ignored, as the stock reader does.  Interlaced
# pictures (rare, and rows out of order) go to the stock reader.
#
PngSig := array[] of {byte 137, byte 80, byte 78, byte 71, byte 13, byte 10, byte 26, byte 10};

readpng(path: string, r: Rect): (ref Scaler, string)
{
	if(bufio == nil)
		bufio = load Bufio Bufio->PATH;
	if(bufio == nil)
		return (nil, "no bufio");
	fd := bufio->open(path, Bufio->OREAD);
	if(fd == nil)
		return (nil, sys->sprint("cannot open: %r"));
	hdr := array[8+8+13+4] of byte;
	if(fd.read(hdr, len hdr) != len hdr)
		return (nil, "not a PNG");
	for(i := 0; i < 8; i++)
		if(hdr[i] != PngSig[i])
			return (nil, "not a PNG");
	if(string hdr[12:16] != "IHDR")
		return (nil, "not a PNG");
	w := be32(hdr, 16);
	h := be32(hdr, 20);
	depth := int hdr[24];
	ctype := int hdr[25];
	if(int hdr[26] != 0 || int hdr[27] != 0)
		return (nil, "unknown PNG compression");
	if(int hdr[28] != 0)
		return (nil, "interlaced");
	if(w <= 0 || h <= 0)
		return (nil, "not a PNG");
	if(w*h > Maxpixels)
		return (nil, sys->sprint("too big (%d×%d): make it smaller first", w, h));
	nc := 0;
	case ctype {
	0 or 3 =>	nc = 1;
	2 =>	nc = 3;
	4 =>	nc = 2;
	6 =>	nc = 4;
	* =>	return (nil, "unknown PNG colour type");
	}
	case depth {
	1 or 2 or 4 =>
		if(ctype != 0 && ctype != 3)
			return (nil, "unknown PNG depth");
	8 =>	;
	16 =>
		if(ctype == 3)
			return (nil, "unknown PNG depth");
	* =>
		return (nil, "unknown PNG depth");
	}
	p := ref Pngrd;
	p.w = w;
	p.ctype = ctype;
	p.depth = depth;
	p.bpp = (nc*depth + 7)/8;
	p.rowsize = (w*nc*depth + 7)/8 + 1;
	p.this = array[p.rowsize] of {* => byte 0};
	p.last = array[p.rowsize] of {* => byte 0};
	p.lum = array[w] of byte;
	p.sc = Scaler.new(w, h, r.dx(), r.dy());
	p.h = h;
	pal: array of byte;

	inflate := load Filter Filter->INFLATEPATH;
	if(inflate == nil)
		return (nil, sys->sprint("cannot load inflate: %r"));
	inflate->init();
	rq: chan of ref Filter->Rq;
	ipid := -1;
	err: string;
	chunk := array[8] of byte;
	done := 0;
Chunks:
	while(err == nil && !done){
		if(fd.read(chunk, 8) != 8){
			err = "PNG cut short";
			break;
		}
		n := be32(chunk, 0);
		t := string chunk[4:8];
		if(n < 0){
			err = "bad PNG chunk";
			break;
		}
		case t {
		"PLTE" =>
			if(n > 3*256 || n % 3){
				err = "bad PNG palette";
				break Chunks;
			}
			pal = array[n] of byte;
			if(fd.read(pal, n) != n){
				err = "PNG cut short";
				break Chunks;
			}
			p.pal = array[256] of {* => byte 255};
			for(i = 0; 3*i+2 < n; i++)
				p.pal[i] = byte ((299*int pal[3*i] + 587*int pal[3*i+1] + 114*int pal[3*i+2]) / 1000);
		"IDAT" =>
			if(ctype == 3 && p.pal == nil){
				err = "PNG palette missing";
				break Chunks;
			}
			if(rq == nil){
				# inflate wants the bare deflate data: skip the
				# zlib header (2 bytes; the Adler sum at the end is
				# left in the chunk)
				if(n < 2){
					err = "bad PNG data";
					break Chunks;
				}
				fd.seek(big 2, Bufio->SEEKRELA);
				n -= 2;
				rq = inflate->start(nil);
			}
			while(n > 0 && err == nil && !done){
				pick m := <-rq {
				Start =>
					ipid = m.pid;
				Fill =>
					k := len m.buf;
					if(k > n)
						k = n;
					if(fd.read(m.buf, k) != k){
						m.reply <-= -1;
						err = "PNG cut short";
						break;
					}
					m.reply <-= k;
					n -= k;
				Result =>
					p.data(m.buf);
					m.reply <-= 0;
				Finished =>
					done = 1;
				Error =>
					err = "PNG data: "+m.e;
				}
			}
			# what is left of the chunk (after the end of the data)
			if(n > 0)
				fd.seek(big n, Bufio->SEEKRELA);
		"IEND" =>
			break Chunks;
		* =>
			fd.seek(big n, Bufio->SEEKRELA);
		}
		fd.seek(big 4, Bufio->SEEKRELA);	# the CRC
	}
	# IDATs over: let inflate finish what it holds
	while(rq != nil && err == nil && !done){
		pick m := <-rq {
		Start =>
			ipid = m.pid;
		Fill =>
			m.reply <-= -1;
			err = "PNG data cut short";
		Result =>
			p.data(m.buf);
			m.reply <-= 0;
		Finished =>
			done = 1;
		Error =>
			err = "PNG data: "+m.e;
		}
	}
	if(!done && ipid >= 0)
		killpid(ipid);
	if(err == nil && p.err != nil)
		err = p.err;
	if(err == nil && p.y < h)
		err = "PNG cut short";
	if(err != nil)
		return (nil, err);
	return (p.sc, nil);
}

killpid(pid: int)
{
	fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}

Pngrd: adt {
	w, h:	int;
	ctype, depth:	int;
	bpp:	int;		# bytes a pixel, at least 1 (the filters' step)
	rowsize:	int;	# with the filter byte
	this, last:	array of byte;
	got:	int;		# bytes of this row so far
	y:	int;		# the row being read
	pal:	array of byte;	# luminance of each palette entry
	lum:	array of byte;
	sc:	ref Scaler;
	err:	string;

	data:	fn(p: self ref Pngrd, b: array of byte);
	row:	fn(p: self ref Pngrd);
};

Pngrd.data(p: self ref Pngrd, b: array of byte)
{
	i := 0;
	while(i < len b && p.err == nil){
		if(p.y >= p.h){
			return;		# trailing bytes: ignore
		}
		k := p.rowsize - p.got;
		if(k > len b - i)
			k = len b - i;
		p.this[p.got:] = b[i:i+k];
		i += k;
		p.got += k;
		if(p.got == p.rowsize){
			p.row();
			(p.this, p.last) = (p.last, p.this);
			p.got = 0;
			p.y++;
		}
	}
}

# unfilter this row (against last) and hand its luminance to the scaler
Pngrd.row(p: self ref Pngrd)
{
	t := p.this;
	l := p.last;
	n := p.rowsize;
	bpp := p.bpp;
	case int t[0] {
	0 =>	;
	1 =>
		for(x := 1 + bpp; x < n; x++)
			t[x] += t[x-bpp];
	2 =>
		for(x := 1; x < n; x++)
			t[x] += l[x];
	3 =>
		for(x := 1; x < n; x++){
			a := int l[x];
			if(x > bpp)
				a += int t[x-bpp];
			t[x] += byte (a/2);
		}
	4 =>
		for(x := 1; x < n; x++){
			a, c: int;
			if(x > bpp){
				a = int t[x-bpp];
				c = int l[x-bpp];
			}else{
				a = 0;
				c = 0;
			}
			b := int l[x];
			pp := a + b - c;
			pa := pp - a;
			if(pa < 0)
				pa = -pa;
			pb := pp - b;
			if(pb < 0)
				pb = -pb;
			pc := pp - c;
			if(pc < 0)
				pc = -pc;
			if(pa <= pb && pa <= pc)
				t[x] += byte a;
			else if(pb <= pc)
				t[x] += byte b;
			else
				t[x] += byte c;
		}
	* =>
		p.err = "bad PNG filter";
		return;
	}
	if(!p.sc.wants(p.y))
		return;		# a row the screen does not use: unfiltered only
	w := p.w;
	g := p.lum;
	bs := p.depth/8;	# bytes a sample (8 or 16 bits: the high byte)
	case p.ctype {
	0 or 3 =>
		if(p.depth < 8){
			d := p.depth;
			mask := (1<<d) - 1;
			per := 8/d;
			for(x := 0; x < w; x++){
				v := (int t[1 + x/per] >> (8 - d*(x%per + 1))) & mask;
				if(p.ctype == 3)
					g[x] = p.pal[v];
				else
					g[x] = byte (v*255/mask);
			}
		}else if(p.ctype == 3){
			for(x := 0; x < w; x++)
				g[x] = p.pal[int t[1+x]];
		}else{
			for(x := 0; x < w; x++)
				g[x] = t[1 + x*bs];
		}
	4 =>
		for(x := 0; x < w; x++)
			g[x] = t[1 + 2*x*bs];
	2 or 6 =>
		step := 3*bs;
		if(p.ctype == 6)
			step = 4*bs;
		for(x := 0; x < w; x++){
			o := 1 + x*step;
			g[x] = byte ((299*int t[o] + 587*int t[o+bs] + 114*int t[o+2*bs]) / 1000);
		}
	}
	p.sc.feed(p.y, g);
}

# 4 tones (what the panel shows: 0, 85, 170, 255) for screen row y, in
# place, as 0..3, with an ordered (Bayer 4x4) dither: stateless, so a part
# redrawn later matches its neighbours, and no worms on the e-ink.
Bayer := array[] of {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

quant4(g: array of byte, y: int)
{
	row := (y & 3) << 2;
	for(x := 0; x < len g; x++){
		t := int g[x] * 3;	# 0..765
		q := t / 255;
		if((t % 255) * 16 > Bayer[row + (x & 3)] * 255 + 127)
			q++;
		if(q > 3)
			q = 3;
		g[x] = byte q;
	}
}
# the size from the header, before decoding anything
size(path, k: string): (int, int, string)
{
	fd := sys->open(path, Sys->OREAD);
	if(fd == nil)
		return (0, 0, sys->sprint("cannot open: %r"));
	buf := array[64*1024] of byte;
	n := sys->read(fd, buf, len buf);
	if(n < 24)
		return (0, 0, "not a picture");
	case k {
	"png" =>
		return (be32(buf, 16), be32(buf, 20), nil);
	"gif" =>
		return (int buf[6] | int buf[7]<<8, int buf[8] | int buf[9]<<8, nil);
	"jpg" =>
		# look for a start of frame (SOF0..SOF15 but DHT, JPG, DAC)
		for(i := 2; i + 9 < n; ){
			if(buf[i] != byte 16rFF){
				i++;
				continue;
			}
			m := int buf[i+1];
			if(m >= 16rC0 && m <= 16rCF && m != 16rC4 && m != 16rC8 && m != 16rCC)
				return (int buf[i+7]<<8 | int buf[i+8], int buf[i+5]<<8 | int buf[i+6], nil);
			if(m == 16rD8 || m == 16rFF || (m >= 16rD0 && m <= 16rD7)){
				i += 2;
				continue;
			}
			i += 2 + (int buf[i+2]<<8 | int buf[i+3]);
		}
		return (0, 0, "no picture size in the first 64 KB");
	}
	return (0, 0, "not a picture");
}

be32(b: array of byte, o: int): int
{
	return int b[o]<<24 | int b[o+1]<<16 | int b[o+2]<<8 | int b[o+3];
}

