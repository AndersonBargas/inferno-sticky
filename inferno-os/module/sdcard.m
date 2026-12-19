#
# The microSD card as the place for apps and their data
# (appl/sticky/lib/sdcard.b, docs/sd-buzzer.md).
#
# The card holds an Inferno kfs file system over the whole of
# /dev/sd0data.  wm/wmstart mounts it on MNT before wm starts, so every
# window sees it (wm and its clients fork the namespace, so a mount made
# later would reach only one window, and a second kfs on the same card
# would corrupt it).  Virgil formats a card that has none, then restarts.
#
Sdcard: module
{
	PATH:	con "/dis/lib/sdcard.dis";

	DEV:	con "/dev/sd0data";
	MNT:	con "/n/sd";

	# state()
	Absent, Foreign, Unmounted, Mounted: con iota;

	init:	fn(): string;
	# what is in the slot, and a line about it ("32 GB", the error)
	state:	fn(): (int, string);
	# mount a kfs card on MNT; nil if done or already mounted
	mount:	fn(): string;
	# erase the card and make an empty kfs on it, for the next boot;
	# its percentage goes on pct (0 to 100) if not nil
	format:	fn(pct: chan of int): string;
};
