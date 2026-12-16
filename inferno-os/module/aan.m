#
# Always-available network link (after aan(8) of Plan 9).
#
# A byte stream between two programs that outlives the network
# connection under it.  Every block written is numbered and kept until
# the other end acknowledges it.  When the connection dies (an error, or
# nothing heard for `timeout' ms), the client dials again, both ends
# say how much they have received, and what was lost in flight is sent
# again.  The programs on either side see one unbroken stream, so a 9P
# session over it keeps its fids and its outstanding requests, and an
# SSL layer pushed over it (mount -C) keeps its keys.
#
# Client: (fd, err) := aan->client("tcp!host!port", nil);
#   fd is the near end of a pipe; read and write it as the connection.
#
# Server: for each accepted connection,
#   (fd, err) := aan->accept(dfd, cfd, nil);
#   fd != nil: a new session, serve it as a fresh connection.
#   fd == nil and err == nil: the connection resumed an existing session.
#   fd == nil and err != nil: refused (not aan, unknown session, ...).
#
Aan: module
{
	PATH:	con "/dis/lib/aan.dis";

	Opts: adt {
		keepalive:	int;	# ms between frames when idle
		timeout:	int;	# ms of silence before the link counts as dead
		giveup:	int;	# client: ms of failed redials before the session ends
		linger:	int;	# server: ms a detached session waits for its client
		verbose:	int;	# log link events on fd 2
	};

	init:	fn(): string;
	defaults:	fn(): ref Opts;
	client:	fn(addr: string, o: ref Opts): (ref Sys->FD, string);
	accept:	fn(dfd, cfd: ref Sys->FD, o: ref Opts): (ref Sys->FD, string);
};
