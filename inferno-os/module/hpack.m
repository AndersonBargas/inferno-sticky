# HPACK (RFC 7541), for appl/cmd/cftunnel/h2.b.
Hpack: module
{
	PATH:	con "/dis/cftunnel/hpack.dis";

	Decoder: adt {
		names:	array of string;	# dynamic table, newest first
		vals:	array of string;
		n:	int;
		size:	int;	# bytes, as RFC 7541 4.1 counts them
		max:	int;	# the limit the peer may use
		cap:	int;	# what we advertised (SETTINGS_HEADER_TABLE_SIZE)

		new:	fn(cap: int): ref Decoder;
		get:	fn(d: self ref Decoder, i: int): (string, string, string);
		add:	fn(d: self ref Decoder, n, v: string);
		evict:	fn(d: self ref Decoder, max: int);
		decode:	fn(d: self ref Decoder, a: array of byte): (list of (string, string), string);
	};

	# a header block, literals without indexing
	encode:	fn(h: list of (string, string)): array of byte;

	init:	fn();
};
