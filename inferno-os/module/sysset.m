#
# System settings of the Sticky, read and written as files.
# Used by /dis/settings.dis (text, for the vt) and /dis/wm/settings.dis.
#
#	/dev/power	energy profile (kernel, volatile)
#	/data/power	profile applied at boot (kernel profload)
#	/dev/epdctl	"scale N" on read; "reboot" restarts the device
#	/data/scale	screen scale applied by the vt at boot
#	/dev/battery	fuel gauge, key=value
#	/dev/charge	the charger, on|off (kernel, volatile)
#	/data/charge	"off" keeps it off from boot (board.c boardload)
#	/dev/buttonsinfo, /dev/buttonsctl	the buttons' release tick ("sound")
#	/data/sound	"on" turns it on at boot (board.c boardload)
#	/dev/buzzer	"freq ms" beeps
#
# Used by the shell commands power, charge, scale and sound too
# (appl/sticky/cmd).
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
	powersaved:	fn(): string;	# profile in /data/power, nil none
	profiledesc:	fn(profile: string): string;

	scale:	fn(): int;		# current (2 without runtime scale)
	canscale:	fn(): int;	# the kernel has runtime scale (/dev/epdctl)
	scalesaved:	fn(): int;	# in /data/scale, -1 none
	setscale:	fn(n: int): string;	# save and restart; returns only on error

	battery:	fn(): string;		# "78% discharging" or nil

	charge:	fn(): int;		# 1 on, 0 off, -1 no charger (/dev/charge)
	chargesaved:	fn(): int;	# 0 if /data/charge says off, else 1
	setcharge:	fn(on, persist: int): string;

	sound:	fn(): int;		# 1 on, 0 off, -1 no buttons device
	soundsaved:	fn(): int;	# 1 if /data/sound says on, else 0
	setsound:	fn(on, persist: int): string;
	beep:	fn(hz, ms: int): string;
	uptime:	fn(secs: int): string;

	keyval:	fn(s, key: string): string;
};
