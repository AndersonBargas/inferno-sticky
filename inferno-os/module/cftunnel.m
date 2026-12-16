# Shared by the pieces of cftunnel, the Cloudflare Tunnel client
# (appl/cmd/cftunnel): one stream of a tunnel connection, whichever
# transport (HTTP/2 or QUIC) carries it.

Hdr: type (string, string);

# One stream the edge opened.  The transport fills rd with what the edge
# sends and ends it with nil; the application sends on wr and ends with
# nil (the transport then closes its side).  On HTTP/2 the request headers
# are in hdrs, and the application answers on resp (a list starting with
# (":status", "200")) before the first wr.  On QUIC hdrs and resp are nil:
# the request is in the stream's own bytes.  An application that gives up
# early sends on abort (buffered) and stops reading rd.
Tstream: adt {
	id:	big;
	hdrs:	list of Hdr;
	rd:	chan of array of byte;
	wr:	chan of array of byte;
	resp:	chan of list of Hdr;
	abort:	chan of int;
};

# A transport: an HTTP/2 or QUIC connection to the edge.  The client opens
# one stream itself (the control stream, carrying the Cap'n Proto RPC); the
# edge opens the rest, which come on incoming.
Transport: module
{
	# start on fd (TLS already done for HTTP/2; UDP for QUIC).  The
	# control stream is returned once the connection is up; incoming
	# carries the edge's streams and gets nil when the connection ends.
	# The string is an error.
	start:	fn(fd: ref Sys->FD, addr: string, incoming: chan of ref Tstream, opt: list of string): (ref Tstream, string);
	stop:	fn();
};

H2PATH: con "/dis/cftunnel/h2.dis";
QUICPATH: con "/dis/cftunnel/quic.dis";
