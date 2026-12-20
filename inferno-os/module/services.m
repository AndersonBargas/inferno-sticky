#
# Services: programs that run in the background, installed like apps
# (apps/README.md) but with a service.json beside their `app' file:
#
#	{
#		"run": "cftunnel -t $token inferno_wm",
#		"start": "manual",
#		"after": "net",
#		"status": "/tmp/cftunnel",
#		"fields": [
#			{"name": "Token", "type": "string", "secret": true,
#			 "regex": "^eyJ[A-Za-z0-9+/=_-]+$", "required": true}
#		]
#	}
#
# run	the command, a module under /dis and its arguments.  $key is the
#	value of that field; a [group] is left out when a field in it is
#	not set.
# start	"manual" or "auto": what a fresh install does at boot
# after	"net": at boot, wait for an IP address before starting
# status	a file the running service keeps; its lines show in Virgil
#	(a line "pid N" is left out)
# fields	what the user sets.  name is what Virgil shows (label, when
#	given, replaces it there); the field's key is the name in lower
#	case, letters, digits, - and _.  type is "string".  secret: typed
#	and shown as dots.  regex: what a value must match.  required:
#	the service does not start without it.
#
# What the user set is in /data/config (docs/settings.md), one entry a
# service, so two services may have fields of the same name:
#
#	service=cftunnel start=auto token=eyJ...
#
# A running service has its process group's id in /tmp/svc/<name>.
#
Services: module
{
	PATH:	con "/dis/lib/services.dis";

	RUNDIR:	con "/tmp/svc";

	Field: adt {
		key:	string;		# the attribute in /data/config
		label:	string;
		kind:	string;		# "string"
		secret:	int;
		regex:	string;		# nil: anything
		required:	int;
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
	set:	fn(name, key, value: string): string;	# no check
	# what is wrong with value for this field, or nil
	check:	fn(f: ref Field, value: string): string;
	# the first required field that is not set, or nil
	missing:	fn(s: ref Service): ref Field;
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
