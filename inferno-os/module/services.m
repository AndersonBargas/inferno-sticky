#
# Services: programs that run in the background, installed like apps
# (apps/README.md) but with a `service' file beside their `app' file:
#
#	run cftunnel [-t $token] [-w $password] inferno_shell
#	start manual
#	after net
#	field token secret Tunnel token (empty: a quick tunnel)
#	status /tmp/cftunnel
#
# run	the command, a module under /dis and its arguments.  $name is the
#	value of the field `name'; a [group] is left out when a field in it
#	is empty.
# start	manual or auto: what a fresh install does at boot
# after	net: at boot, wait for an IP address before starting
# field	name kind label: something to set.  kind is text or secret (shown
#	as dots)
# status	a file the running service keeps; its lines show in Virgil
#	(a line "pid N" is left out)
#
# What the user set is in /data/svc/<name>, one "key value" a line (the
# fields, and "start auto|manual"), kept apart from the package so an
# update does not lose it.  A running service has its process group's id
# in /tmp/svc/<name>.
#
Services: module
{
	PATH:	con "/dis/lib/services.dis";

	CONFDIR:	con "/data/svc";
	RUNDIR:	con "/tmp/svc";

	Field: adt {
		name:	string;
		kind:	string;		# "text" or "secret"
		label:	string;
	};

	Service: adt {
		name:	string;
		title:	string;
		desc:	string;
		version:	string;
		dir:	string;		# the package's folder
		run:	string;
		start:	string;		# the package's default: "manual" or "auto"
		after:	string;		# "net" or nil
		fields:	list of ref Field;
		status:	string;		# a file, or nil
	};

	init:	fn(): string;

	all:	fn(): array of ref Service;
	lookup:	fn(name: string): ref Service;

	get:	fn(name, key: string): string;
	set:	fn(name, key, value: string): string;
	auto:	fn(s: ref Service): int;		# starts at boot
	setauto:	fn(s: ref Service, on: int): string;

	running:	fn(name: string): int;
	start:	fn(s: ref Service): string;
	stop:	fn(name: string): string;
	status:	fn(s: ref Service): list of string;

	# start every service set to auto; returns at once (those that
	# wait for the network start when it has an address)
	boot:	fn();
};
