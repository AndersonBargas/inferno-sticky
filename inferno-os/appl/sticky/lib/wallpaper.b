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

include "readdir.m";
	readdir: Readdir;

include "wallpaper.m";

Dirs := array[] of {"/lib/wallpapers", "/data/wallpapers", "/n/sd/wallpapers"};

init()
{
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	readdir = load Readdir Readdir->PATH;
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

saved(): string
{
	fd := sys->open(Saved, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	s := string buf[0:n];
	while(s != nil && (s[len s-1] == '\n' || s[len s-1] == ' '))
		s = s[0:len s-1];
	return s;
}

save(path: string): string
{
	fd := sys->create(Saved, Sys->OWRITE, 8r644);
	if(fd == nil)
		return sys->sprint("cannot save: %r");
	if(path != nil && sys->fprint(fd, "%s\n", path) < 0)
		return sys->sprint("cannot save: %r");
	return nil;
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

read(d: ref Display, path: string, r: Rect): (ref Image, string)
{
	{
		return load0(d, path, r);
	}exception e{
	"*" =>
		return (nil, "cannot read the picture: "+e);
	}
}

load0(d: ref Display, path: string, r: Rect): (ref Image, string)
{
	k := kind(path);
	if(k == nil)
		return (nil, "not a picture");
	w, h: int;
	g: array of byte;
	if(k == "bit"){
		im := d.open(path);
		if(im == nil)
			return (nil, sys->sprint("cannot open: %r"));
		w = im.r.dx();
		h = im.r.dy();
		if(w*h > Maxpixels)
			return (nil, "too big");
		grey := d.newimage(Rect((0, 0), (w, h)), Draw->GREY8, 0, Draw->White);
		if(grey == nil)
			return (nil, sys->sprint("no memory: %r"));
		grey.draw(grey.r, im, nil, im.r.min);
		g = array[w*h] of byte;
		grey.readpixels(grey.r, g);
	}else{
		(dw, dh, err) := size(path, k);
		if(err != nil)
			return (nil, err);
		if(dw*dh > Maxpixels)
			return (nil, sys->sprint("too big (%d×%d): make it smaller first", dw, dh));
		(g, w, h, err) = decode(path, k);
		if(err != nil)
			return (nil, err);
	}
	out := cover(g, w, h, r.dx(), r.dy());
	g = nil;
	img := d.newimage(r, Draw->GREY8, 0, Draw->White);
	if(img == nil)
		return (nil, sys->sprint("no memory: %r"));
	quant4(out, r.dx(), r.dy());
	img.writepixels(r, out);
	return (img, nil);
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

# decode with the stock readers; the luminance, one byte a pixel
decode(path, k: string): (array of byte, int, int, string)
{
	if(bufio == nil)
		bufio = load Bufio Bufio->PATH;
	if(bufio == nil)
		return (nil, 0, 0, "no bufio");
	p := "";
	case k {
	"png" =>	p = RImagefile->READPNGPATH;
	"jpg" =>	p = RImagefile->READJPGPATH;
	"gif" =>	p = RImagefile->READGIFPATH;
	}
	rd := load RImagefile p;
	if(rd == nil)
		return (nil, 0, 0, sys->sprint("cannot load %s: %r", p));
	rd->init(bufio);
	fd := bufio->open(path, Bufio->OREAD);
	if(fd == nil)
		return (nil, 0, 0, sys->sprint("cannot open: %r"));
	(ri, err) := rd->read(fd);
	fd = nil;
	if(ri == nil)
		return (nil, 0, 0, err);
	w := ri.r.dx();
	h := ri.r.dy();
	n := w*h;
	g := array[n] of byte;
	case ri.chandesc {
	RImagefile->CY =>
		g[0:] = ri.chans[0][0:n];
	RImagefile->CRGB =>
		(rc, gc, bc) := (ri.chans[0], ri.chans[1], ri.chans[2]);
		for(i := 0; i < n; i++)
			g[i] = byte ((299*int rc[i] + 587*int gc[i] + 114*int bc[i]) / 1000);
	RImagefile->CRGB1 =>
		m := ri.cmap;
		c := ri.chans[0];
		for(i := 0; i < n; i++){
			j := 3*int c[i];
			if(j + 2 < len m)
				g[i] = byte ((299*int m[j] + 587*int m[j+1] + 114*int m[j+2]) / 1000);
			else
				g[i] = byte 255;
		}
	* =>
		return (nil, 0, 0, "unknown colour layout");
	}
	return (g, w, h, nil);
}

# Scale g (w×h) to cover W×H, keeping the middle: a box average when the
# picture is larger (a photo), the nearest pixel when it is smaller.
cover(g: array of byte, w, h, W, H: int): array of byte
{
	# the part of the picture that is kept, in the screen's proportions
	cw := w;
	ch := h;
	if(w*H > h*W)
		cw = h*W/H;
	else
		ch = w*H/W;
	if(cw < 1)
		cw = 1;
	if(ch < 1)
		ch = 1;
	ox := (w - cw)/2;
	oy := (h - ch)/2;
	out := array[W*H] of byte;
	if(cw <= W){
		for(y := 0; y < H; y++){
			sy := oy + y*ch/H;
			for(x := 0; x < W; x++)
				out[y*W + x] = g[sy*w + ox + x*cw/W];
		}
		return out;
	}
	sum := array[W*H] of int;
	cnt := array[W*H] of int;
	for(y := 0; y < ch; y++){
		row := (y*H/ch)*W;
		src := (oy + y)*w + ox;
		for(x := 0; x < cw; x++){
			k := row + x*W/cw;
			sum[k] += int g[src + x];
			cnt[k]++;
		}
	}
	for(i := 0; i < W*H; i++)
		if(cnt[i] > 0)
			out[i] = byte (sum[i]/cnt[i]);
	return out;
}

# 4 tones (what the panel shows: 0, 85, 170, 255), in place, with an
# ordered (Bayer 4x4) dither: stateless, so a part redrawn later matches
# its neighbours, and no worms on the e-ink.
Bayer := array[] of {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

quant4(g: array of byte, W, H: int)
{
	for(y := 0; y < H; y++){
		row := (y & 3) << 2;
		for(x := 0; x < W; x++){
			t := int g[y*W + x] * 3;	# 0..765
			q := t / 255;
			if((t % 255) * 16 > Bayer[row + (x & 3)] * 255 + 127)
				q++;
			if(q > 3)
				q = 3;
			g[y*W + x] = byte (q * 85);
		}
	}
}
