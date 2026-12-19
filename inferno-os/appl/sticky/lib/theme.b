implement Theme;

#
# The Sticky's themes (see module/theme.m).  Nothing but tables and two
# files: /data/theme holds the name, /dev/theme takes the Tk colours.
#

include "sys.m";
	sys: Sys;

include "theme.m";

themes: array of ref Colors;

init()
{
	sys = load Sys Sys->PATH;
	if(themes != nil)
		return;
	themes = array[] of {
	ref Colors(
		"paradiso", "Paradiso",
		"1-bit paper: black on white, fastest on e-ink",
		1,
		"bg #ffffff" :: "fg #000000" ::
		"activebg #ffffff" :: "activefg #000000" ::
		"selbg #000000" :: "selfg #ffffff" ::
		"select #000000" :: "disabled #000000" ::
		"highlight #000000" :: nil,
		"#000000", "#ffffff",
		"#c0c0c0", "#000000",	# idle: the 1-bit dot grey (libtk)
		int 16rFFFFFFFF, int 16rFFFFFFFF, int 16r000000FF),
	ref Colors(
		"purgatorio", "Purgatorio",
		"paper with grey desktop and idle titles",
		0,
		"bg #ffffff" :: "fg #000000" ::
		"activebg #ffffff" :: "activefg #000000" ::
		"selbg #000000" :: "selfg #ffffff" ::
		"select #000000" :: "disabled #606060" ::
		"highlight #000000" :: nil,
		"#000000", "#ffffff",
		"#b0b0b0", "#000000",
		int 16r606060FF, int 16rFFFFFFFF, int 16r000000FF),
	ref Colors(
		"inferno", "Inferno",
		"the classic Inferno look, grey and blue",
		0,
		nil,
		"blue", "white",
		"#aaaaaa", "white",
		int 16r777777FF, int 16rFFFFFFFF, int 16r000000FF),
	};
}

names(): list of string
{
	l: list of string;
	for(i := len themes - 1; i >= 0; i--)
		l = themes[i].name :: l;
	return l;
}

get(name: string): ref Colors
{
	for(i := 0; i < len themes; i++)
		if(themes[i].name == name)
			return themes[i];
	return nil;
}

saved(): string
{
	fd := sys->open(File, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[64] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	s := string buf[0:n];
	for(i := 0; i < len s; i++)
		if(s[i] == '\n' || s[i] == ' ' || s[i] == '\t')
			return s[0:i];
	return s;
}

current(): ref Colors
{
	if((c := get(saved())) != nil)
		return c;
	return get(Default);
}

save(name: string): string
{
	if(get(name) == nil)
		return "no theme " + name;
	fd := sys->create(File, Sys->OWRITE, 8r666);
	if(fd == nil)
		return sys->sprint("cannot write %s: %r", File);
	if(sys->fprint(fd, "%s\n", name) < 0)
		return sys->sprint("cannot write %s: %r", File);
	return nil;
}

apply(c: ref Colors): string
{
	if(c == nil)
		return "no theme";
	fd := sys->open(Ctl, Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("cannot open %s: %r", Ctl);
	# mono first: the shades of the group colours follow it
	s := "reset\nmono " + string c.mono + "\n";
	for(l := c.tk; l != nil; l = tl l)
		s += hd l + "\n";
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("%s: %r", Ctl);
	return nil;
}
