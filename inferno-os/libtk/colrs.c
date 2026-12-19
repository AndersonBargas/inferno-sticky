#include "lib9.h"
#include "draw.h"
#include "tk.h"

#define RGB(R,G,B) ((R<<24)|(G<<16)|(B<<8)|(0xff))

static void	themeapply(TkEnv*);

enum
{
	tkBackR		= 0xdd,		/* Background base color */
	tkBackG 	= 0xdd,
	tkBackB 	= 0xdd,

	tkSelectR	= 0xb0,		/* Check box selected color */
	tkSelectG	= 0x30,
	tkSelectB	= 0x60,

	tkSelectbgndR	= 0x40,		/* Selected item background */
	tkSelectbgndG	= 0x40,
	tkSelectbgndB	= 0x40
};

typedef struct Coltab Coltab;
struct Coltab {
	int	c;
	ulong rgba;
	int shade;
};

static Coltab coltab[] =
{
	TkCbackgnd,
		RGB(tkBackR, tkBackG, tkBackB),
		TkSameshade,
	TkCbackgndlght,
		RGB(tkBackR, tkBackG, tkBackB),
		TkLightshade,
	TkCbackgnddark,
		RGB(tkBackR, tkBackG, tkBackB),
		TkDarkshade,
	TkCactivebgnd,
		RGB(tkBackR+0x10, tkBackG+0x10, tkBackB+0x10),
		TkSameshade,
	TkCactivebgndlght,
		RGB(tkBackR+0x10, tkBackG+0x10, tkBackB+0x10),
		TkLightshade,
	TkCactivebgnddark,
		RGB(tkBackR+0x10, tkBackG+0x10, tkBackB+0x10),
		TkDarkshade,
	TkCactivefgnd,
		RGB(0, 0, 0),
		TkSameshade,
	TkCforegnd,
		RGB(0, 0, 0),
		TkSameshade,
	TkCselect,
		RGB(tkSelectR, tkSelectG, tkSelectB),
		TkSameshade,
	TkCselectbgnd,
		RGB(tkSelectbgndR, tkSelectbgndG, tkSelectbgndB),
		TkSameshade,
	TkCselectbgndlght,
		RGB(tkSelectbgndR, tkSelectbgndG, tkSelectbgndB),
		TkLightshade,
	TkCselectbgnddark,
		RGB(tkSelectbgndR, tkSelectbgndG, tkSelectbgndB),
		TkDarkshade,
	TkCselectfgnd,
		RGB(0xff, 0xff, 0xff),
		TkSameshade,
	TkCdisablefgnd,
		RGB(0x88, 0x88, 0x88),
		TkSameshade,
	TkChighlightfgnd,
		RGB(0, 0, 0),
		TkSameshade,
	TkCtransparent,
		DTransparent,
		TkSameshade,
	-1,
};

void
tksetenvcolours(TkEnv *env)
{
	Coltab *c;

	c = &coltab[0];
	while(c->c != -1) {
		env->colors[c->c] = tkrgbashade(c->rgba, c->shade);
		env->set |= (1<<c->c);
		c++;
	}
	themeapply(env);
}

/*
 * Theme (the reTerminal Sticky's /dev/theme).  A theme overrides the
 * built-in colours above for every toplevel created afterwards, and in
 * mono mode (1 bit per pixel, for e-ink) every colour Tk allocates is
 * black or white and the 3D reliefs are drawn in black and white.
 *
 *	tkthemectl("bg #ffffff")	set one colour (names in themenames)
 *	tkthemectl("mono 1")		1-bit colours
 *	tkthemectl("reset")		back to the built-in colours
 */
int	tkmono;

static ulong	themecol[TkNcolor];
static ulong	themeset;

static struct {
	char*	name;
	int	c;
	int	group;		/* the colour heads a group of 3 (base, light, dark) */
} themenames[] = {
	"fg",		TkCforegnd,		0,
	"bg",		TkCbackgnd,		1,
	"select",	TkCselect,		0,
	"selbg",	TkCselectbgnd,		1,
	"selfg",	TkCselectfgnd,		0,
	"activebg",	TkCactivebgnd,		1,
	"activefg",	TkCactivefgnd,		0,
	"disabled",	TkCdisablefgnd,		0,
	"highlight",	TkChighlightfgnd,	0,
	nil
};

/* 1-bit: what is near paper (the panel's top level) is white, the rest ink */
ulong
tkmonorgba(ulong rgba)
{
	int r, g, b, a, y;

	if(rgba == DTransparent || rgba == DNotacolor)
		return rgba;
	r = (rgba>>24)&0xff;
	g = (rgba>>16)&0xff;
	b = (rgba>>8)&0xff;
	a = rgba&0xff;
	y = (r*30 + g*59 + b*11)/100;
	if(y >= 0xc0)
		return 0xffffff00UL | a;
	return (ulong)a;
}

static void
themeapply(TkEnv *env)
{
	int i;

	for(i = 0; i < TkNcolor; i++)
		if(themeset & (1<<i)){
			env->colors[i] = themecol[i];
			env->set |= (1<<i);
		}
}

static int
hexval(char *s, ulong *v)
{
	ulong x;
	int n, c;

	if(*s == '#')
		s++;
	x = 0;
	for(n = 0; n < 8; n++){
		c = s[n];
		if(c >= '0' && c <= '9')
			c -= '0';
		else if(c >= 'a' && c <= 'f')
			c -= 'a' - 10;
		else if(c >= 'A' && c <= 'F')
			c -= 'A' - 10;
		else
			break;
		x = (x<<4) | c;
	}
	if(n == 6)
		x = (x<<8) | 0xff;
	else if(n != 8)
		return -1;
	*v = x;
	return 0;
}

char*
tkthemectl(char *s)
{
	char *p, *e;
	ulong v;
	int i, c;

	while(*s == ' ' || *s == '\t')
		s++;
	if(strncmp(s, "reset", 5) == 0){
		themeset = 0;
		tkmono = 0;
		return nil;
	}
	if(strncmp(s, "mono", 4) == 0){
		p = s+4;
		while(*p == ' ' || *p == '\t')
			p++;
		tkmono = *p == '1';
		return nil;
	}
	for(i = 0; themenames[i].name != nil; i++){
		p = themenames[i].name;
		if(strncmp(s, p, strlen(p)) != 0)
			continue;
		e = s + strlen(p);
		if(*e != ' ' && *e != '\t')
			continue;
		while(*e == ' ' || *e == '\t')
			e++;
		if(hexval(e, &v) < 0)
			return "theme: colour is #rrggbb";
		c = themenames[i].c;
		themecol[c] = v;
		themeset |= 1<<c;
		if(themenames[i].group){
			themecol[c+TkLightshade] = tkrgbashade(v, TkLightshade);
			themecol[c+TkDarkshade] = tkrgbashade(v, TkDarkshade);
			themeset |= (1<<(c+TkLightshade)) | (1<<(c+TkDarkshade));
		}
		return nil;
	}
	return "theme: use mono 0|1, reset, or fg|bg|select|selbg|selfg|activebg|activefg|disabled|highlight #rrggbb";
}

int
tkthemestr(char *buf, int n)
{
	char *p, *e;
	int i;

	p = buf;
	e = buf + n;
	p = seprint(p, e, "mono %d\n", tkmono);
	for(i = 0; themenames[i].name != nil; i++)
		if(themeset & (1<<themenames[i].c))
			p = seprint(p, e, "%s #%.6lux\n", themenames[i].name, themecol[themenames[i].c]>>8);
	return p - buf;
}
