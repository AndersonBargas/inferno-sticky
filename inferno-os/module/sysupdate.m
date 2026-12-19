#
# Updates over the air and apps from outside, for wm/virgil.
#
# The system: the newest release of the repository on GitHub (the one
# .github/workflows/release.yml publishes) is read from its
# manifest.json; install() streams kernel.bin into /dev/otakernel and
# rootfs.img into /dev/otarootfs (the A/B slots of os/esp32s3/ota.c,
# docs/ota.md), checks both SHA-256 sums against the manifest and
# commits; the next boot is a trial that confirm() keeps.
#
# Apps: a catalog (CATALOG, which .github/workflows/apps.yml builds
# from apps/ and publishes in the release tagged "apps", plus any other
# catalogs listed in /data/apps/sources) names packages: a tar of .dis
# files.  Apps are not in the system image (apps/README.md).  An installed
# app lives in /n/sd/apps/<name>/ when a kfs microSD card is mounted
# (module/sdcard.m), otherwise in /data/apps/<name>/:
#
#	app	name, version, title, run, desc, source (one "key value" a line)
#	dis/	its .dis files, laid out as under /dis
#
# and its data files.  run() starts it in a namespace of its own with
# dis/ bound after the system's /dis (so an app can add modules but never
# replace one) and its folder as the current directory, where it finds
# its files.
#
# Catalog lines (apps.txt), tab separated, '#' starts a comment:
#
#	name version size sha256 file run title description
#
# file is relative to the catalog's URL unless it is a whole URL; run
# is the module under /dis to start ("wm/tetris"), with arguments.
#
Sysupdate: module
{
	PATH:	con "/dis/lib/sysupdate.dis";

	REPO:	con "AndersonBargas/inferno-sticky";
	BOARD:	con "reterminal-sticky";
	LATEST:	con "https://github.com/"+REPO+"/releases/latest/download/";
	CATALOG:	con "https://github.com/"+REPO+"/releases/download/apps/apps.txt";
	APPDIR:	con "/data/apps";
	SDAPPDIR:	con "/n/sd/apps";
	SOURCES:	con "/data/apps/sources";
	RELEASE:	con "/data/release";	# "version commit" of the last release written
	UPDATESRC:	con "/data/lib/updates";	# another URL for manifest.json and the parts (a mirror, a fork), optional

	Part: adt {
		file:	string;
		size:	int;
		sha256:	string;
	};

	Release: adt {
		version:	string;
		commit:	string;
		date:	string;
		board:	string;
		base:	string;		# the URL the parts are relative to
		kernel:	ref Part;
		rootfs:	ref Part;
	};

	# what /dev/ota says
	Ota: adt {
		ok:	int;		# the A/B layout is there
		why:	string;		# if not, why
		commit:	string;		# the running kernel's ("3fa1b2c4"), or nil
		version:	string;	# the release it came from, when known
		trial:	int;		# this boot is on trial
		left:	int;		# seconds left to confirm (-1: no deadline)
		staged:	int;		# the next boot goes to the other slot
	};

	App: adt {
		name:	string;
		version:	string;
		size:	int;
		sha256:	string;
		url:	string;
		run:	string;
		title:	string;
		desc:	string;
		source:	string;	# the catalog it came from
		dir:	string;	# installed: its folder
	};

	init:	fn(): string;

	ota:	fn(): ref Ota;
	latest:	fn(): (ref Release, string);
	newer:	fn(r: ref Release, o: ref Ota): int;
	install:	fn(r: ref Release, progress: chan of string): string;
	confirm:	fn(): string;
	rollback:	fn(): string;
	cancel:	fn(): string;
	reboot:	fn(): string;

	sources:	fn(): list of string;
	catalog:	fn(): (array of ref App, string);
	appdir:	fn(): string;	# where addapp installs
	installed:	fn(): array of ref App;
	lookup:	fn(name: string): ref App;
	addapp:	fn(a: ref App, progress: chan of string): string;
	removeapp:	fn(name: string): string;
	run:	fn(ctxt: ref Draw->Context, a: ref App): string;
};
