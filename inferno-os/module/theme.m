#
# The Sticky's themes: the colours of Tk, of the window titles and of the
# desktop.  The theme in use is the name kept in /data/theme (paradiso when
# there is none); wmstart applies it at boot, before the first window:
# the Tk colours go to the kernel through /dev/theme (libtk/colrs.c), the
# rest is read by the wm (desktop) and the title bars.
#
#	paradiso	1 bit, black on paper: every Tk colour is black or
#			white, so the e-ink panel only ever needs its fast
#			mono update.  The default.
#	purgatorio	paper with greys where nothing changes often (the
#			desktop and the inactive titles), the design of
#			docs/ux-design.md
#	inferno		the stock Inferno look: grey widgets, blue focus
#
# A theme applies to the windows made after it: wm/virgil saves the
# choice and restarts the device.
#
Theme: module
{
	PATH:	con "/dis/lib/theme.dis";
	File:	con "/data/theme";
	Ctl:	con "/dev/theme";
	Default:	con "paradiso";

	Colors: adt {
		name:	string;
		label:	string;
		desc:	string;
		mono:	int;		# 1-bit (Tk colours are black or white)
		tk:	list of string;	# lines for /dev/theme, after "reset" and "mono"
		titlebg:	string;		# focused title bar
		titlefg:	string;
		idlebg:	string;		# title bar without the focus
		idlefg:	string;
		desktop:	int;		# wm background, RGBA
		paper:	int;		# window paper, RGBA (wmclient apps)
		ink:	int;		# text and lines, RGBA
	};

	init:	fn();
	names:	fn(): list of string;
	get:	fn(name: string): ref Colors;	# nil: no such theme
	current:	fn(): ref Colors;		# /data/theme, or the default
	saved:	fn(): string;			# the name in /data/theme, nil none
	save:	fn(name: string): string;	# nil or error
	apply:	fn(c: ref Colors): string;	# Tk colours to /dev/theme
};
