#
# Installing over an app without a moment in which a power loss, a reset
# or an error loses it (issue #143).  The new version is written beside
# the old one and takes its place whole:
#
#	<top>/<name>.new	being written; whole once its `app' file is there,
#			which is written last
#	<top>/<name>.old	the version it replaces, between two renames
#	<top>/<name>.rm	being removed
#
# No app has a `.' in its name, so none of these is taken for one.
# settle() finishes or undoes what was cut; wm/wmstart runs it at boot.
#
Appswap: module
{
	PATH:	con "/dis/lib/appswap.dis";

	MAXNAME:	con 23;	# with the suffix, the file systems' 27

	init:	fn(): string;
	begin:	fn(top, name: string): (string, string);	# the folder to fill, or an error
	commit:	fn(top, name: string): string;	# once it is filled, `app' last
	abandon:	fn(top, name: string);	# instead of commit
	remove:	fn(top, name: string): string;
	settle:	fn(top: string);
	whole:	fn(dir: string): int;	# does it have all of its `app' file?
};
