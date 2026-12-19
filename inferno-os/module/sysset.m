#
# System settings of the Sticky, read and written as files.
#
# The live state is in the kernel's ctl files; the kernel keeps nothing
# across a restart and reads no file.  What the next boot applies is in
# /data/config, an attrdb(6) file (docs/settings.md):
#
#	power=balanced			profile; cpu=160 only the CPU
#	autosleep=300 sleepmode=xtal sleepio=gpio
#	scale=2				before the screen is attached
#	charge=off  sound=on  uartlog=off
#	theme=paradiso  wallpaper=/lib/wallpapers/x.bit
#	timezone=/locale/America_Sao_Paulo
#	stream=battery period=60 rec=on	one entry per stream
#	ntp=pool.ntp.org  ntpsync=6h	read by timesync (docs/timesync.md)
#
# /dis/sysinit.dis calls apply() at boot, which writes them to:
#
#	/dev/power	energy profile and light sleep
#	/dev/epdctl	"scale N" (and "reboot" restarts the device)
#	/dev/charge	the charger, on|off
#	/dev/buttonsctl	"sound on|off", the buttons' release tick
#	/dev/logctl	"uart on|off", the kernel log on the UART
#	/mnt/streams/ctl	"<stream> <period>", "rec <stream> on|off"
#
# Used by wm/virgil, the shell commands (power, charge, scale, sound),
# lib/theme, lib/wallpaper and sysinit.
#
Sysset: module
{
	PATH:	con "/dis/lib/sysset.dis";

	Profiles:	con "saver balanced performance";

	Config:	con "/data/config";
	Streamsctl:	con "/mnt/streams/ctl";
	Tzfile:	con "/tmp/timezone";	# bound over /locale/timezone at boot
	Header:	con "# /data/config: this Sticky's settings, attrdb(6) (docs/settings.md).\n# sysinit applies them at boot by writing the ctl files.\n";

	Power: adt {
		profile:	string;
		cpu:	int;
		quiet:	int;
		wake:	int;
		reset:	string;	# cause of the last reset, "0x1"
		uptime:	int;	# seconds
	};

	init:	fn();

	# /data/config
	get:	fn(attr: string): string;	# first value, nil none
	set:	fn(attr, val: string): string;	# nil val drops it; nil or error
	entries:	fn(attr: string): list of list of (string, string);
	setentry:	fn(key, kval: string, pairs: list of (string, string)): string;
	dbentries:	fn(file, attr: string): list of list of (string, string);	# any attrdb file
	attrline:	fn(pairs: list of (string, string)): string;	# a=v ..., quoted as attrdb wants
	apply:	fn(): string;		# boot: the settings to the ctl files

	zone:	fn(): string;		# the zone file in use, "/locale/UTC"
	setzone:	fn(path: string): string;	# save it and reach every window now

	power:	fn(): ref Power;
	setpower:	fn(profile: string, persist: int): string;	# nil or error
	powersaved:	fn(): string;	# power= in /data/config, nil none
	profiledesc:	fn(profile: string): string;

	scale:	fn(): int;		# current (2 without runtime scale)
	canscale:	fn(): int;	# the kernel has runtime scale (/dev/epdctl)
	scalesaved:	fn(): int;	# scale= in /data/config, -1 none
	savescale:	fn(n: int): string;	# save for the next boot only
	setscale:	fn(n: int): string;	# save and restart; returns only on error

	battery:	fn(): string;		# "78% discharging" or nil

	charge:	fn(): int;		# 1 on, 0 off, -1 no charger (/dev/charge)
	chargesaved:	fn(): int;	# 0 if charge=off, else 1
	setcharge:	fn(on, persist: int): string;

	sound:	fn(): int;		# 1 on, 0 off, -1 no buttons device
	soundsaved:	fn(): int;	# 1 if sound=on, else 0
	setsound:	fn(on, persist: int): string;
	beep:	fn(hz, ms: int): string;
	uptime:	fn(secs: int): string;

	keyval:	fn(s, key: string): string;
};
