#include "lib9.h"
#include "kernel.h"
#include "draw.h"

/*
 * Default version: treat as file name
 */

Subfont*
_getsubfont(Display *d, char *name)
{
	int fd;
	Subfont *f;

	fd = libopen(name, OREAD);
		
	if(fd < 0)
		return 0;	/* the caller reports it: _fontsubfont */
	/*
	 * unlock display so i/o happens with display released, unless
	 * user is doing his own locking, in which case this could break things.
	 * _getsubfont is called only from string.c and stringwidth.c,
	 * which are known to be safe to have this done.
	 */
	unlockdisplay(d);
	f = readsubfont(d, name, fd, 1);
	lockdisplay(d);
	libclose(fd);
	return f;
}

/*
 * Load the subfont cachechars asked for (name is the subfontname it gave).
 * 1: call cachechars again.  0: the font cannot draw this character, use
 * another.
 *
 * A subfont whose file does not exist is remembered: from then on loadchar
 * draws its range with the font's own character 0, as it does for a
 * character in no range, with no file opened and nothing printed.  Any other
 * failure (no memory, say) may pass, so that one is tried again.  Each is
 * reported once for each font.
 */
int
_fontsubfont(Font *f, char *name)
{
	int i;
	Cachefont *cf;
	char err[ERRMAX];

	cf = nil;
	for(i=0; i<f->nsub; i++)
		if(f->sub[i]->subfontname == name){
			cf = f->sub[i];
			break;
		}
	if(cf != nil && cf->missing)
		return 0;
	kwerrstr("");	/* no memory leaves no message: not an older one */
	if(_getsubfont(f->display, name) != 0)
		return 1;
	err[0] = 0;
	kgerrstr(err, sizeof err);
	if(cf == nil)
		return 0;
	if(strstr(err, "does not exist") != nil){
		cf->missing = 1;
		_drawprint(2, "font %s: no file %s\n", f->name, name);
	}else{
		if(!cf->told)
			_drawprint(2, "font %s: %s: %s\n", f->name, name, err);
		cf->told = 1;
		return 0;
	}
	return cf->min > 0;	/* the range of character 0 has no stand-in */
}
