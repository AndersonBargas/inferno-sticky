#include "lib9.h"
#include "draw.h"

static int	fontresize(Font*, int, int, int);
static int	freeup(Font*);

#define	PJW	0	/* use NUL==pjw for invisible characters */

/*
 * Rune vazio de 4 bytes.  NAO usar L"": no xtensa-esp32s3-elf o wchar_t
 * tem 2 bytes (__SIZEOF_WCHAR_T__=2, __WCHAR_TYPE__=short unsigned int)
 * e Rune tem 4.  Ler *(Rune*)L"" devolve os 2 bytes do literal mais os 2
 * bytes seguintes em .rodata -- quase sempre != 0, e ai' o laco do
 * cachechars nunca termina no NUL da string: ele anda para fora do
 * buffer e morre em EXCCAUSE 15 (foi o bug dos clientes Tk, round 60).
 */
static Rune	emptyrunes[] = {0};

#ifdef FONTDBG
/* ponteiros de dado validos neste port: DROM/PSRAM/DRAM do ESP32-S3 */
static int
ptrok(void *p)
{
	ulong u = (ulong)p;

	return (u >= 0x3c400000UL && u < 0x3d000000UL) ||
	       (u >= 0x3fc00000UL && u < 0x3fe00000UL);
}
#endif

int
cachechars(Font *f, char **ss, Rune **rr, ushort *cp, int max, int *wp, char **subfontname)
{
	int i, th, sh, h, ld, w, rw, wid, nc;
	char *sp;
	Rune r, *rp, vr;
	ulong a;
	Cacheinfo *c, *tc, *ec;

#ifdef FONTDBG
	{
		static int ncc;
		char *sp0 = ss != nil ? *ss : nil;

		if(ncc < 80 || !ptrok(sp0) || !ptrok(f))
			_drawprint(2, "cc#%d f=%p %s ncache=%d sp=%p ra=%p\n",
				ncc, f, ptrok(f) ? f->name : "?", ptrok(f) ? f->ncache : -1,
				sp0, __builtin_return_address(0));
		if(ncc < 80 && ptrok(sp0))
			_drawprint(2, "cc#%d s=\"%.20s\" b0=%2.2ux b4=%2.2ux b8=%2.2ux bc=%2.2ux rp=%p *rp=%ux\n",
				ncc, sp0, (uchar)sp0[0], (uchar)sp0[4], (uchar)sp0[8], (uchar)sp0[12],
				(void*)emptyrunes, (uint)emptyrunes[0]);
		ncc++;
	}
#endif
	if(ss){
		sp = *ss;
		rp = emptyrunes;
	}else{
		sp = "";
		rp = *rr;
	}
	wid = 0;
	*subfontname = 0;
	for(i=0; (*sp || *rp) && i<max; sp+=w, rp+=rw){
		if(ss){
			r = *(uchar*)sp;
			if(r < Runeself)
				w = 1;
			else{
				w = chartorune(&vr, sp);
				r = vr;
			}
			rw = 0;
		}else{
			r = *rp;
			w = 0;
			rw = 1;
		}
#ifdef FONTDBG
		if(r >= 0x80 || !ptrok(sp)){
			_drawprint(2, "cc: i=%d rune=%x sp=%p w=%d f=%s\n",
				i, (uint)r, sp, w, ptrok(f) ? f->name : "?");
			if(ptrok(sp))
				_drawprint(2, "cc: bytes %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux\n",
					(uchar)sp[0], (uchar)sp[1], (uchar)sp[2], (uchar)sp[3],
					(uchar)sp[4], (uchar)sp[5], (uchar)sp[6], (uchar)sp[7]);
		}
#endif

		sh = (17 * (uint)r) & (f->ncache-NFLOOK-1);
		c = &f->cache[sh];
		ec = c+NFLOOK;
		h = sh;
		while(c < ec){
			if(c->value==r && c->age)
				goto Found;
			c++;
			h++;
		}
	
		/*
		 * Not found; toss out oldest entry
		 */
		a = ~0;
		th = sh;
		tc = &f->cache[th];
		while(tc < ec){
			if(tc->age < a){
				a = tc->age;
				h = th;
				c = tc;
			}
			tc++;
			th++;
		}

		if(a && (f->age-a)<500){	/* kicking out too recent; resize */
			nc = 2*(f->ncache-NFLOOK) + NFLOOK;
			if(nc <= MAXFCACHE){
				if(i == 0)
					fontresize(f, f->width, nc, f->maxdepth);
				/* else flush first; retry will resize */
				break;
			}
		}

		if(c->age == f->age)	/* flush pending string output */
			break;

		ld = loadchar(f, r, c, h, i, subfontname);
#ifdef FONTDBG
		if(ld < 0)
			_drawprint(2, "cc: loadchar=-1 rune=%x sub=%s f=%s\n", (uint)r,
				ptrok(*subfontname) ? *subfontname : "?", f->name);
#endif
		if(ld <= 0){
			if(ld == 0)
				continue;
			break;
		}
		c = &f->cache[h];	/* may have reallocated f->cache */
	
	    Found:
		wid += c->width;
		c->age = f->age;
		cp[i] = h;
		i++;
	}
	if(ss)
		*ss = sp;
	else
		*rr = rp;
	*wp = wid;
	return i;
}

void
agefont(Font *f)
{
	Cacheinfo *c, *ec;
	Cachesubf *s, *es;

	f->age++;
	if(f->age == 65536){
		/*
		 * Renormalize ages
		 */
		c = f->cache;
		ec = c+f->ncache;
		while(c < ec){
			if(c->age){
				c->age >>= 2;
				c->age++;
			}
			c++;
		}
		s = f->subf;
		es = s+f->nsubf;
		while(s < es){
			if(s->age){
				if(s->age<SUBFAGE && s->cf->name != nil){
					/* clean up */
/*					if(s->f != display->defaultsubfont) */	/* plan 9 uses this */
					if(s->f)
						freesubfont(s->f);
					s->cf = nil;
					s->f = nil;
					s->age = 0;
				}else{
					s->age >>= 2;
					s->age++;
				}
			}
			s++;
		}
		f->age = (65536>>2) + 1;
	}
}

static Subfont*
cf2subfont(Cachefont *cf, Font *f)
{
	char *name;
	Subfont *sf;
	int depth;

	name = cf->subfontname;
	if(name == nil){
		depth = 0;
		if(f->display){
			if(f->display->image)
				depth = f->display->image->depth;
		}
		name = subfontname(cf->name, f->name, depth);
		if(name == nil)
			return nil;
		cf->subfontname = name;
	}
	sf = lookupsubfont(f->display, name);
	return sf;
}

/* return 1 if load succeeded, 0 if failed, -1 if must retry */
int
loadchar(Font *f, Rune r, Cacheinfo *c, int h, int noflush, char **subfontname)
{
	int i, oi, wid, top, bottom;
	Rune pic;
	Fontchar *fi;
	Cachefont *cf;
	Cachesubf *subf, *of;
	uchar *b;

	pic = r;
    Again:
	for(i=0; i<f->nsub; i++){
		cf = f->sub[i];
		if(cf->min<=pic && pic<=cf->max)
			goto Found;
	}
    TryPJW:
	if(pic != PJW){
		pic = PJW;
		goto Again;
	}
	return 0;

    Found:
	/*
	 * Choose exact or oldest
	 */
	oi = 0;
	subf = &f->subf[0];
	for(i=0; i<f->nsubf; i++){
		if(cf == subf->cf)
			goto Found2;
		if(subf->age < f->subf[oi].age)
			oi = i;
		subf++;
	}
	subf = &f->subf[oi];

	if(subf->f){
		if(f->age-subf->age>SUBFAGE || f->nsubf>MAXSUBF){
    Toss:
			/* ancient data; toss */
			freesubfont(subf->f);
			subf->cf = nil;
			subf->f = nil;
			subf->age = 0;
		}else{				/* too recent; grow instead */
			of = f->subf;
			f->subf = malloc((f->nsubf+DSUBF)*sizeof *subf);
			if(f->subf == nil){
				f->subf = of;
				goto Toss;
			}
			memmove(f->subf, of, (f->nsubf+DSUBF)*sizeof *subf);
			memset(f->subf+f->nsubf, 0, DSUBF*sizeof *subf);
			subf = &f->subf[f->nsubf];
			f->nsubf += DSUBF;
			free(of);
		}
	}
	subf->age = 0;
	subf->cf = nil;
	subf->f = cf2subfont(cf, f);
	if(subf->f == nil){
		if(cf->subfontname == nil)
			goto TryPJW;
		*subfontname = cf->subfontname;
		return -1;
	}

	subf->cf = cf;
	if(subf->f->ascent > f->ascent){
		/* should print something? this is a mistake in the font file */
		/* must prevent c->top from going negative when loading cache */
		Image *b;
		int d, t;
		d = subf->f->ascent - f->ascent;
		b = subf->f->bits;
		draw(b, b->r, b, nil, addpt(b->r.min, Pt(0, d)));
		draw(b, Rect(b->r.min.x, b->r.max.y-d, b->r.max.x, b->r.max.y), f->display->black, nil, b->r.min);
		for(i=0; i<subf->f->n; i++){
			t = subf->f->info[i].top-d;
			if(t < 0)
				t = 0;
			subf->f->info[i].top = t;
			t = subf->f->info[i].bottom-d;
			if(t < 0)
				t = 0;
			subf->f->info[i].bottom = t;
		}
		subf->f->ascent = f->ascent;
	}

    Found2:
	subf->age = f->age;

	pic += cf->offset;
	if(pic-cf->min >= subf->f->n)
		goto TryPJW;
	fi = &subf->f->info[pic - cf->min];
	if(fi->width == 0)
		goto TryPJW;
	wid = (fi+1)->x - fi->x;
	if(f->width < wid || f->width == 0 || f->maxdepth < subf->f->bits->depth){
		/*
		 * Flush, free, reload (easier than reformatting f->b)
		 */
		if(noflush)
			return -1;
		if(f->width < wid)
			f->width = wid;
		if(f->maxdepth < subf->f->bits->depth)
			f->maxdepth = subf->f->bits->depth;
		i = fontresize(f, f->width, f->ncache, f->maxdepth);
		if(i <= 0)
			return i;
		/* c is still valid as didn't reallocate f->cache */
	}
	c->value = r;
	top = fi->top + (f->ascent-subf->f->ascent);
	bottom = fi->bottom + (f->ascent-subf->f->ascent);
	c->width = fi->width;
	c->x = h*f->width;
	c->left = fi->left;
	/*
	 * PERF (sessao de performance, docs/port-plan.md §77): aqui havia um
	 * `flushimage(f->display, 0)' por GLIFO carregado ("flush any pending
	 * errors").  Neste port o flush e' um write que BLOQUEIA no Dis:
	 * `release()' antes, `kchanio', `acquire()' depois -- com o
	 * escalonamento cooperativo do kernel isso custa uma volta inteira
	 * pelo escalonador (~370 ms medidos no silicio, com ~13 kprocs).
	 * O compose do primeiro frame carrega ~150 glifos: ~55 s so' nisso
	 * (o vidro nao recebia nem o primeiro refresh em 60 s).
	 *
	 * A ordenacao nao precisa do flush: o 'l' (load) entra no MESMO
	 * buffer de draw, depois dos draws que ja' estavam pendentes, e o
	 * `bufimage' so' descarrega quando falta espaco (a ordem se mantem).
	 * Ele existia para adiantar um erro pendente; sem ele o erro aparece
	 * no proximo flush natural (o commit, o readpixels ou o refresh da
	 * tela).
	 */
	if (f->cacheimage == 0)
		return 0;
	b = bufimage(f->display, 37);
	if(b == 0)
		return 0;
	b[0] = 'l';
	BPLONG(b+1, f->cacheimage->id);
	BPLONG(b+5, subf->f->bits->id);
	BPSHORT(b+9, c-f->cache);
	BPLONG(b+11, c->x);
	BPLONG(b+15, top);
	BPLONG(b+19, c->x+((fi+1)->x-fi->x));
	BPLONG(b+23, bottom);
	BPLONG(b+27, fi->x);
	BPLONG(b+31, fi->top);
	b[35] = fi->left;
	b[36] = fi->width;
	return 1;
}

/* release all subfonts, return number freed */
static
int
freeup(Font *f)
{
	Cachesubf *s, *es;
	int nf;

	if(f->sub[0]->name == nil)	/* font from mkfont; don't free */
		return 0;
	s = f->subf;
	es = s+f->nsubf;
	nf = 0;
	while(s < es){
		if(s->age){
			freesubfont(s->f);
			s->cf = nil;
			s->f = nil;
			s->age = 0;
			nf++;
		}
		s++;
	}
	return nf;
}

/* return whether resize succeeded && f->cache is unchanged */
static int
fontresize(Font *f, int wid, int ncache, int depth)
{
	Cacheinfo *i;
	int ret;
	Image *new;
	uchar *b;
	Display *d;

	ret = 0;
	d = f->display;
	if(depth <= 0)
		depth = 1;
	if(wid == 0)
		wid = 1;

	new = allocimage(d, Rect(0, 0, ncache*wid, f->height), CHAN1(CGrey, depth), 0, 0);
	if(new == nil){
		_drawprint(2, "font cache resize failed: %r\n");
/*		abort(); */
		goto Return;
	}
	/*
	 * (perf §77.12: o `flushimage(d, 0)' que ficava aqui era so' para
	 * adiantar um erro pendente; a ordenacao que importa e' o flush
	 * depois do 'i', que continua abaixo.)
	 */
	b = bufimage(d, 1+4+4+1);
	if(b == 0){
		freeimage(new);
		goto Return;
	}
	b[0] = 'i';
	BPLONG(b+1, new->id);
	BPLONG(b+5, ncache);
	b[9] = f->ascent;
	if(flushimage(d, 0) < 0){
		_drawprint(2, "resize: init failed: %r\n");
		freeimage(new);
		goto Return;
	}
	freeimage(f->cacheimage);
	f->cacheimage = new;
	f->width = wid;
	f->maxdepth = depth;
	ret = 1;
	if(f->ncache != ncache){
		i = malloc(ncache*sizeof f->cache[0]);
		if(i != nil){
			ret = 0;
			free(f->cache);
			f->ncache = ncache;
			f->cache = i;
		}
		/* else just wipe the cache clean and things will be ok */
	}
    Return:
	memset(f->cache, 0, f->ncache*sizeof f->cache[0]);
	return ret;
}
