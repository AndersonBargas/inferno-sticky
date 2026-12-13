#include "lib9.h"
#include "kernel.h"
#include "draw.h"

/*
 * Fontpack -- uma familia de fontes do Inferno (o texto do .font + todas
 * as subfontes que ele referencia) num arquivo so'.
 * Ver docs/port-plan.md, round 79 (§78).
 *
 * O `.font' do Inferno e' um indice de subfontes.  Abrir uma familia pelo
 * caminho normal custa 1 abertura para o texto, 1 abertura por FAIXA
 * (o `emoji.NN' aparece 59 vezes, uma por faixa de runes) so' para o
 * `subfontname()' conferir que o arquivo existe, e mais 1 abertura +
 * leitura por subfonte distinta -- 73 aberturas para a familia `text.NN'.
 * No silicio cada abertura e' uma caminhada de path no devroot com
 * release/acquire do Dis (~10 ms): ~1,3 s por fonte, 11,6 s para as 5.
 *
 * Aqui o `openfont()' ja' leu o arquivo inteiro (malloc + libreadn); se a
 * magia for "MFP1", openfontpack() monta as Images a partir da RAM pelo
 * MESMO caminho de decodificacao do creadimage() (o formato "compressed"
 * do Inferno) e deixa cada Subfont instalada no cache com o nome
 * "<pack>#<subfonte>".  O buildfont() continua sendo o parser do texto, e
 * cada Cachefont recebe o `subfontname' pronto: o `cf2subfont()' acha a
 * subfonte no cache sem abrir nada.
 *
 * O blob de cada subfonte e' o arquivo original BYTE A BYTE (cabecalho
 * "compressed\n", blocos da imagem e a tabela Fontchar): nenhum byte de
 * imagem e' re-codificado, entao o que chega na tela e' identico ao
 * caminho antigo.  Se um blob nao decodificar, aquele Cachefont fica sem
 * `subfontname' e cai no caminho normal (o arquivo solto continua no FS,
 * no mesmo diretorio do pack) -- o pack degrada para lento, nao para
 * errado.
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
 * Pre-carga (ver main.c): o kernel le' os packs do root FS para a RAM
 * ANTES do Dis subir, com kopen/kread (chamada direta, sem
 * release/acquire).  Na Mesa o openfont acha o buffer pelo nome e nao
 * faz NENHUMA chamada lib* -- que no silicio custa ~325 ms cada.
 * Sao ~126 KB no total (8 MB de PSRAM), lidos uma vez no boot.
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

/* le n bytes do cursor *pp (sem passar de e); 0 se nao couber */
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
 * Copia fiel do creadimage() (libdraw/creadimage.c) com o `libreadn(fd)'
 * trocado por um cursor na RAM.  O `font' do creadimage e' 1 (o caminho
 * das subfontes o passa em dolock|2), entao o _twiddlecompressed() das
 * imagens antigas nao entra -- igual ao caminho do readsubfonti().
 * O cursor *pp avanca ate' o fim da imagem (onde comeca a tabela
 * Fontchar).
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
 * Porta do readsubfonti() + creadimage() a partir da RAM: devolve a
 * Subfont ja' instalada no cache do display com o nome `name' (o
 * allocsubfont() faz o installsubfont()).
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
 * Monta o Font a partir do pack (o buffer `buf' com `n' bytes ja' na RAM;
 * o chamador libera).  Devolve nil se o cabecalho/o texto nao servirem --
 * aí' o openfont() nao tem o que fazer com o arquivo.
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
	/* o cleanup (Out) percorre names[0..nsub): zera antes de qualquer
	 * goto, senao um malloc que falhou deixaria lixo para o free */
	if(names != nil)
		memset(names, 0, nsub*sizeof names[0]);
	if(ok != nil)
		memset(ok, 0, nsub);
	if(names == nil || ok == nil || offs == nil || lens == nil)
		goto Bad;

	/* indice: nome / offset / tamanho de cada subfonte */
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
	 * Decodifica cada subfonte UMA vez.  O nome do cache carrega o
	 * caminho do pack: duas familias com uma subfonte em comum (o
	 * emoji.13 do text.13 e do mono.13) ganham duas copias, ~2 KB --
	 * e' o preco de manter o pack autossuficiente.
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
	 * O buildfont escreve NULs no buffer (termina os nomes).  O pack
	 * pre-carregado nao pode ser alterado -- o mesmo buffer serve os 5
	 * openfont e um 2o open do mesmo pack -- entao o texto vai para uma
	 * copia de 1,8 KB.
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
	 * O subfontname de cada Cachefont passa a ser o nome do cache:
	 * cf2subfont() -> lookupsubfont() acha a Subfont e nao abre nada.
	 * Sem o `ok' (blob ilegivel) fica nil e o caminho antigo vale --
	 * as subfontes soltas continuam no FS, no diretorio do pack.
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
