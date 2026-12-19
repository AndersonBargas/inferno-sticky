#
# A small HTTPS client for downloads: GET a URL over TLS 1.3 (the
# cftls client that Charon and cftunnel use, with the Mozilla roots in
# /lib/tls/ca.pem), following redirects.  For the updater and the app
# installer of wm/virgil (module/sysupdate.m), which fetch release
# assets from GitHub: github.com answers with a redirect to
# release-assets.githubusercontent.com.
#
#	(fd, length, err) := https->get(url);
#
# fd carries the body; length is its size, or -1 when the server did
# not say (the body is then read to the end).  A chunked body is
# decoded on the way.  Only https: and http: URLs.  Roots of a private
# server (a mirror, a catalog of your own) go in LOCALCA, added to the
# Mozilla list.
#
Https: module
{
	PATH:	con "/dis/lib/https.dis";
	CAFILE:	con "/lib/tls/ca.pem";
	LOCALCA:	con "/data/lib/tls/ca.pem";	# more roots of this unit (a private server), optional
	AGENT:	con "Inferno-Sticky/1.0";

	init:	fn(): string;
	get:	fn(url: string): (ref Sys->FD, int, string);
};
