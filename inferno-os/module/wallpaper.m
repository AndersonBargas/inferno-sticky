#
# The desktop's picture: what the wm paints where no window is.
#
#	/data/wallpaper	the path of the picture, absent or empty for none
#	/lib/wallpapers	pictures that come with the system
#	/data/wallpapers, /n/sd/wallpapers	the person's own
#
# Pictures are PNG, JPEG, GIF or Inferno image files (.bit).  They are
# turned grey, scaled to cover the screen (the middle is kept) and kept
# in 4 tones, which is what the e-ink panel shows.  Decoding is plain
# Limbo in the Dis heap, so a picture is refused above Maxpixels: a
# photo straight from a phone has to be made smaller first
# (scripts/mkwallpaper.py, docs/wm-home.md).  A PNG is decoded a row at
# a time into the screen-sized result; the result is kept in
# /data/wallpaper.bit and used again while the picture and the screen
# are the same (lib/wallpaper.b).
#
# Used by wm/wm (paints it) and wm/virgil (picks it).
#
Wallpaper: module
{
	PATH:	con "/dis/lib/wallpaper.dis";
	Maxpixels:	con 1000000;

	Pic: adt {
		path:	string;
		label:	string;		# the file name, without the suffix
	};

	init:	fn();
	# the pictures found, the system's first
	pictures:	fn(): array of ref Pic;
	# the path in /data/wallpaper, nil for none
	saved:	fn(): string;
	save:	fn(path: string): string;
	label:	fn(path: string): string;
	# the picture made ready for a screen r of display d: an image of
	# rectangle r in GREY2 (the panel's 4 tones), or nil and why
	read:	fn(d: ref Draw->Display, path: string, r: Draw->Rect): (ref Draw->Image, string);
};
