#include "lib9.h"
#include "kernel.h"
#include "draw.h"

/*
 * Fontpack -- one Inferno font family (the .font text plus every subfont
 * it references) in a single file.
 * See docs/port-plan.md, round 79 (§78).
 *
 * Inferno's `.font' is an index of subfonts.  Opening a family the normal
 * way costs 1 open for the text, 1 open per RANGE (the `emoji.NN' appears
 * 59 times, one per rune range) just for `subfontname()' to check that the
 * file exists, and 1 more open + read per distinct subfont -- 73 opens for
 * the `text.NN' family.  On silicon each open is a path walk in devroot
 * with a Dis release/acquire (~10 ms): ~1.3 s per font, 11.6 s for the 5.
 *
 * Here `openfont()' has already read the whole file (malloc +
 * libreadn); if the magic is "MFP1", openfontpack() builds the Images
 * from RAM through the SAME decoding path as creadimage() (Inferno's
 * "compressed" format) and leaves each Subfont installed in the cache
 * under the name "<pack>#<subfont>".  buildfont() is still the text
 * parser, and each Cachefont gets its `subfontname' ready: `cf2subfont()'
 * finds the subfont in the cache without opening anything.
 *
 * Each subfont's blob is the original file BYTE FOR BYTE ("compressed\n"
 * header, image blocks and the Fontchar table): no image byte is
 * re-encoded, so what reaches the screen is identical to the old path.
 * If a blob does not decode, that Cachefont is left without a
 * `subfontname' and falls back to the normal path (the loose file is
 * still in the FS, in the same directory as the pack) -- the pack degrades
 * to slow, not to wrong.
 */

#define MFP_MAGIC	"MFP1"
#define MFP_HDR		20

static ulong
mfpgetl(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

int
isfontpack(uchar *buf, long n)
{
	return n >= MFP_HDR && memcmp(buf, MFP_MAGIC, 4) == 0;
}

/*
 * Preload (see main.c): the kernel reads the packs from the root FS into
 * RAM BEFORE Dis starts, with kopen/kread (direct call, no
 * release/acquire).  In Mesa openfont finds the buffer by name and makes
 * NO lib* call -- which costs ~325 ms each on silicon.  That is ~126 KB in
 * total (8 MB of PSRAM), read once at boot.
 */
typedef struct Packed Packed;
struct Packed
{
	char	*name;
	uchar	*data;
	long	len;
};

enum { NPACKED = 8 };
static Packed	packed[NPACKED];
static int	npacked;

int
fontpackpreload(char *path)
{
	int fd, n, r;
	Dir *d;
	uchar *b;

	if(npacked >= NPACKED)
		return 0;
	fd = kopen(path, OREAD);
	if(fd < 0)
		return 0;
	d = kdirfstat(fd);
	if(d == nil || d->length <= 0 || d->length > 1<<20){
		free(d);
		kclose(fd);
		return 0;
	}
	n = d->length;
	free(d);
	b = malloc(n);
	if(b == nil){
		kclose(fd);
		return 0;
	}
	r = kread(fd, b, n);
	kclose(fd);
	if(r != n || !isfontpack(b, n)){
		free(b);
		return 0;
	}
	packed[npacked].name = strdup(path);
	if(packed[npacked].name == nil){
		free(b);
		return 0;
	}
	packed[npacked].data = b;
	packed[npacked].len = n;
	npacked++;
	return 1;
}

uchar*
fontpackdata(char *name, long *len)
{
	int i;

	for(i = 0; i < npacked; i++)
		if(strcmp(packed[i].name, name) == 0){
			*len = packed[i].len;
			return packed[i].data;
		}
	return nil;
}

/* read n bytes from cursor *pp (never past e); 0 if it does not fit */
static int
mfpread(uchar **pp, uchar *e, void *dst, int n)
{
	uchar *p = *pp;

	if(e - p < n)
		return 0;
	memmove(dst, p, n);
	*pp = p + n;
	return 1;
}

/*
 * Faithful copy of creadimage() (libdraw/creadimage.c) with
 * `libreadn(fd)' replaced by a cursor in RAM.  creadimage's `font' is 1
 * (the subfont path passes dolock|2), so the _twiddlecompressed() of old
 * images does not apply -- same as the readsubfonti() path.
 * The cursor *pp advances to the end of the image (where the Fontchar
 * table starts).
 */
static Image*
memcreadimage(Display *d, uchar **pp, uchar *e)
{
	char hdr[5*12+1];
	Rectangle r;
	int m, nb, miny, maxy, new, ldepth, ncblock;
	uchar *buf, *a;
	Image *i;
	ulong chan;

	if(!mfpread(pp, e, hdr, 5*12))
		return nil;
	hdr[5*12] = 0;

	/*
	 * distinguish new channel descriptor from old ldepth.
	 * channel descriptors have letters as well as numbers,
	 * while ldepths are a single digit formatted as %-11d.
	 */
	new = 0;
	for(m=0; m<10; m++){
		if(hdr[m] != ' '){
			new = 1;
			break;
		}
	}
	if(hdr[11] != ' '){
		kwerrstr("fontpack: bad format");
		return nil;
	}
	if(new){
		hdr[11] = '\0';
		if((chan = strtochan(hdr)) == 0){
			kwerrstr("fontpack: bad channel string %s", hdr);
			return nil;
		}
	}else{
		ldepth = ((int)hdr[10])-'0';
		if(ldepth<0 || ldepth>3){
			kwerrstr("fontpack: bad ldepth %d", ldepth);
			return nil;
		}
		chan = drawld2chan[ldepth];
	}
	r.min.x=atoi(hdr+1*12);
	r.min.y=atoi(hdr+2*12);
	r.max.x=atoi(hdr+3*12);
	r.max.y=atoi(hdr+4*12);
	if(r.min.x>r.max.x || r.min.y>r.max.y){
		kwerrstr("fontpack: bad rectangle");
		return nil;
	}

	i = allocimage(d, r, chan, 0, 0);
	if(i == nil)
		return nil;
	ncblock = _compblocksize(r, i->depth);
	buf = malloc(ncblock);
	if(buf == nil){
		freeimage(i);
		return nil;
	}
	miny = r.min.y;
	while(miny != r.max.y){
		if(!mfpread(pp, e, hdr, 2*12)){
		Errout:
			freeimage(i);
			free(buf);
			return nil;
		}
		maxy = atoi(hdr+0*12);
		nb = atoi(hdr+1*12);
		if(maxy<=miny || r.max.y<maxy){
			kwerrstr("fontpack: bad maxy %d", maxy);
			goto Errout;
		}
		if(nb<=0 || ncblock<nb){
			kwerrstr("fontpack: bad count %d", nb);
			goto Errout;
		}
		if(!mfpread(pp, e, buf, nb))
			goto Errout;
		a = bufimage(i->display, 21+nb);
		if(a == nil)
			goto Errout;
		a[0] = 'Y';
		BPLONG(a+1, i->id);
		BPLONG(a+5, r.min.x);
		BPLONG(a+9, miny);
		BPLONG(a+13, r.max.x);
		BPLONG(a+17, maxy);
		memmove(a+21, buf, nb);
		miny = maxy;
	}
	free(buf);
	return i;
}

/*
 * Port of readsubfonti() + creadimage() from RAM: returns the Subfont
 * already installed in the display cache under `name' (allocsubfont()
 * does the installsubfont()).
 */
static Subfont*
memreadsubfont(Display *d, char *name, uchar *p, uchar *e)
{
	char hdr[3*12+1];
	int n;
	Fontchar *fc;
	Subfont *f;
	Image *i;

	if(e - p < 11 || memcmp(p, "compressed\n", 11) != 0){
		kwerrstr("fontpack: %s: nao e compressed", name);
		return nil;
	}
	p += 11;
	i = memcreadimage(d, &p, e);
	if(i == nil)
		return nil;
	if(e - p < 3*12){
		freeimage(i);
		return nil;
	}
	memmove(hdr, p, 3*12);
	hdr[3*12] = 0;
	p += 3*12;
	n = atoi(hdr);
	if(n <= 0 || n > 0x7FFF){
		kwerrstr("fontpack: %s: n=%d", name, n);
		freeimage(i);
		return nil;
	}
	if(e - p < 6*(n+1)){
		kwerrstr("fontpack: %s: tabela Fontchar curta", name);
		freeimage(i);
		return nil;
	}
	fc = malloc(sizeof(Fontchar)*(n+1));
	if(fc == nil){
		freeimage(i);
		return nil;
	}
	_unpackinfo(fc, p, n);
	f = allocsubfont(name, n, atoi(hdr+12), atoi(hdr+24), fc, i);
	if(f == nil){
		free(fc);
		freeimage(i);
		return nil;
	}
	return f;
}

/*
 * Build the Font from the pack (buffer `buf' with `n' bytes already in
 * RAM; the caller frees it).  Returns nil if the header/text do not fit --
 * then openfont() has nothing to do with the file.
 */
Font*
openfontpack(Display *d, uchar *buf, long n, char *name)
{
	char **names;
	uchar *ok;
	ulong *offs, *lens;
	uchar *p, *e;
	long textlen, indexoff, dataoff, off, len;
	int i, j, nsub, nl, textoff;
	Font *fnt;
	Cachefont *cf;
	Subfont *sf;
	char nm[128];
	char *sname, *txt;

	names = nil;
	ok = nil;
	offs = lens = nil;
	fnt = nil;

	if(!isfontpack(buf, n))
		return nil;
	nsub = mfpgetl(buf+4);
	textlen = mfpgetl(buf+8);
	indexoff = mfpgetl(buf+12);
	dataoff = mfpgetl(buf+16);
	textoff = MFP_HDR;
	if(nsub <= 0 || nsub > 4096 || textlen <= 0 || indexoff < textoff ||
	   dataoff < indexoff || dataoff > n || textlen > indexoff - textoff){
		kwerrstr("fontpack: %s: cabecalho invalido", name);
		return nil;
	}
	if(buf[textoff+textlen-1] != 0){	/* buildfont quer o texto terminado */
		kwerrstr("fontpack: %s: texto sem NUL", name);
		return nil;
	}

	names = malloc(nsub*sizeof names[0]);
	ok = malloc(nsub);
	offs = malloc(nsub*sizeof offs[0]);
	lens = malloc(nsub*sizeof lens[0]);
	/* the cleanup (Out) walks names[0..nsub): clear it before any
	 * goto, otherwise a failed malloc leaves garbage for free */
	if(names != nil)
		memset(names, 0, nsub*sizeof names[0]);
	if(ok != nil)
		memset(ok, 0, nsub);
	if(names == nil || ok == nil || offs == nil || lens == nil)
		goto Bad;

	/* index: name / offset / size of each subfont */
	p = buf + indexoff;
	e = buf + n;
	for(i = 0; i < nsub; i++){
		if(e - p < 2)
			goto Bad;
		nl = p[0] | p[1]<<8;
		p += 2;
		if(nl <= 0 || nl >= sizeof nm || e - p < nl + 8)
			goto Bad;
		memmove(nm, p, nl);
		nm[nl] = 0;
		p += nl;
		off = mfpgetl(p);
		len = mfpgetl(p+4);
		p += 8;
		if(off < dataoff || off > n || len <= 0 || len > n - off)
			goto Bad;
		names[i] = strdup(nm);
		if(names[i] == nil)
			goto Bad;
		offs[i] = off;
		lens[i] = len;
	}

	/*
	 * Decode each subfont ONCE.  The cache name carries the pack path:
	 * two families sharing a subfont (emoji.13 in text.13 and mono.13)
	 * get two copies, ~2 KB -- the price of keeping the pack
	 * self-contained.
	 */
	for(i = 0; i < nsub; i++){
		sname = smprint("%s#%s", name, names[i]);
		if(sname == nil)
			goto Bad;
		if(lookupsubfont(d, sname) != nil){
			ok[i] = 1;		/* ja' instalada (2o open do pack) */
			free(sname);
			continue;
		}
		sf = memreadsubfont(d, sname, buf+offs[i], buf+offs[i]+lens[i]);
		if(sf != nil)
			ok[i] = 1;
		else
			_drawprint(2, "fontpack: %s: subfonte %s\n", name, names[i]);
		free(sname);
	}

	/*
	 * buildfont writes NULs into the buffer (it terminates the names).
	 * The preloaded pack must not be modified -- the same buffer serves
	 * all 5 openfont calls and a 2nd open of the same pack -- so the
	 * text goes into a 1.8 KB copy.
	 */
	txt = malloc(textlen);
	if(txt == nil)
		goto Bad;
	memmove(txt, buf+textoff, textlen);
	fnt = buildfont(d, txt, name);
	free(txt);
	if(fnt == nil)
		goto Bad;
	/*
	 * Each Cachefont's subfontname becomes the cache name:
	 * cf2subfont() -> lookupsubfont() finds the Subfont and opens
	 * nothing.  Without `ok' (unreadable blob) it stays nil and the old
	 * path applies -- the loose subfonts remain in the FS, in the pack's
	 * directory.
	 */
	for(i = 0; i < fnt->nsub; i++){
		cf = fnt->sub[i];
		for(j = 0; j < nsub; j++){
			if(!ok[j] || strcmp(cf->name, names[j]) != 0)
				continue;
			cf->subfontname = smprint("%s#%s", name, names[j]);
			if(cf->subfontname == nil){
				freefont(fnt);
				fnt = nil;
				goto Out;
			}
			break;
		}
	}
	goto Out;

Bad:
	if(fnt){
		freefont(fnt);
		fnt = nil;
	}
Out:
	if(names){
		for(i = 0; i < nsub; i++)
			free(names[i]);
		free(names);
	}
	free(ok);
	free(offs);
	free(lens);
	return fnt;
}
