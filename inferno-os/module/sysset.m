#
# System settings of the Sticky, read and written as files.
# Used by /dis/settings.dis (text, for the vt) and /dis/wm/settings.dis.
#
#	/dev/power	energy profile (kernel, volatile)
#	/data/power	profile applied at boot (kernel profload)
#	/dev/epdctl	"scale N" on read; "reboot" restarts the device
#	/data/scale	screen scale applied by the vt at boot
#	/dev/battery	fuel gauge, key=value
#
Sysset: module
{
	PATH:	con "/dis/lib/sysset.dis";

	Profiles:	con "saver balanced performance";

	Power: adt {
		profile:	string;
		cpu:	int;
		quiet:	int;
		wake:	int;
		saved:	string;
		uptime:	int;	# seconds
	};

	init:	fn();

	power:	fn(): ref Power;
	setpower:	fn(profile: string, persist: int): string;	# nil or error
	profiledesc:	fn(profile: string): string;

	scale:	fn(): int;		# current (2 without runtime scale)
	canscale:	fn(): int;	# the kernel has runtime scale (/dev/epdctl)
	scalesaved:	fn(): int;	# in /data/scale, -1 none
	setscale:	fn(n: int): string;	# save and restart; returns only on error

	battery:	fn(): string;		# "78% discharging" or nil
	uptime:	fn(secs: int): string;

	keyval:	fn(s, key: string): string;
};
