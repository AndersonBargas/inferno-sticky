#include "lib9.h"
#include "kernel.h"
#include "draw.h"

/*
 * Le o arquivo inteiro e entrega ao parser.  Se for um fontpack (magia
 * "MFP1", ver libdraw/fontpack.c e docs/port-plan.md §78), o proprio
 * parser monta as subfontes da RAM; senao e' o texto de um .font e o
 * buildfont() resolve as subfontes pelos arquivos soltos.
 */
Font*
openfont(Display *d, char *name)
{
	Font *fnt;
	int fd, i, n;
	long pn;
	char *buf;
	uchar *pack;
	Dir *dir;

	/*
	 * Pack pre-carregado no boot (main.c): zero chamadas lib*, que no
	 * silicio custam ~325 ms cada (release/acquire do Dis).  E' o
	 * caminho das 5 fontes da Mesa -- ver docs/port-plan.md §78.
	 */
	pack = fontpackdata(name, &pn);
	if(pack != nil){
		fnt = openfontpack(d, pack, pn, name);
		if(fnt != nil)
			return fnt;
		kwerrstr("fontpack: %s ilegivel", name);
		return nil;
	}

	fd = libopen(name, OREAD);
	if(fd < 0)
		return 0;

	if((dir = libdirfstat(fd)) == nil){
    Err0:
		libclose(fd);
		return 0;
	}
	n = dir->length;
	free(dir);
	buf = malloc(n+1);
	if(buf == 0)
		goto Err0;
	buf[n] = 0;
	i = libreadn(fd, buf, n);
	libclose(fd);
	if(i != n){
		free(buf);
		return 0;
	}
	if(isfontpack((uchar*)buf, n))
		fnt = openfontpack(d, (uchar*)buf, n, name);
	else
		fnt = buildfont(d, buf, name);
	free(buf);
	return fnt;
}
