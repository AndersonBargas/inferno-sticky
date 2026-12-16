# Cap'n Proto: the wire format (encoding.html at capnproto.org) and the
# stream framing, enough for the RPC that cloudflared's tunnel speaks.
#
# Reading follows any pointer (struct, list, far, capability) in any
# segment.  Building writes one segment that grows as needed.

Capnp: module
{
	PATH:	con "/dis/lib/capnp.dis";

	# list element sizes
	Evoid, Ebit, Ebyte, E2, E4, E8, Eptr, Ecomposite: con iota;

	Msg: adt {
		segs:	array of array of byte;

		root:	fn(m: self ref Msg): (ref Struct, string);
	};

	# a struct read from a message: data section and pointer section
	Struct: adt {
		m:	ref Msg;
		seg:	int;
		data:	int;	# byte offset of the data section
		dwords:	int;
		ptrs:	int;	# byte offset of the pointer section
		nptrs:	int;

		u8:	fn(s: self ref Struct, off: int): int;
		u16:	fn(s: self ref Struct, off: int): int;
		u32:	fn(s: self ref Struct, off: int): int;	# low 32 bits, as int
		u64:	fn(s: self ref Struct, off: int): big;
		bit:	fn(s: self ref Struct, n: int): int;
		ptr:	fn(s: self ref Struct, i: int): ref Struct;	# nil if null or not a struct
		lst:	fn(s: self ref Struct, i: int): ref List;	# nil if null or not a list
		text:	fn(s: self ref Struct, i: int): string;
		data_:	fn(s: self ref Struct, i: int): array of byte;
		cap:	fn(s: self ref Struct, i: int): int;	# capability index, -1 if none
		isnull:	fn(s: self ref Struct, i: int): int;
	};

	List: adt {
		m:	ref Msg;
		seg:	int;
		off:	int;	# byte offset of the first element
		n:	int;
		esz:	int;
		dwords:	int;	# composite: per element
		nptrs:	int;

		elem:	fn(l: self ref List, i: int): ref Struct;	# composite or pointer-free lists
		text:	fn(l: self ref List, i: int): string;		# List(Text)
		bytes:	fn(l: self ref List): array of byte;		# List(UInt8), Data, Text
	};

	# reading: a framed message from a byte array (returns the message and
	# the bytes used), or nil and 0 if the array does not yet hold a whole one
	parse:	fn(a: array of byte): (ref Msg, int, string);
	# reading from a file descriptor, blocking; nil at end of file
	readmsg:	fn(fd: ref Sys->FD): (ref Msg, string);

	Builder: adt {
		buf:	array of byte;
		n:	int;	# bytes used

		new:	fn(): ref Builder;
		root:	fn(b: self ref Builder, dwords, nptrs: int): ref BStruct;
		bytes:	fn(b: self ref Builder): array of byte;	# framed for a stream
		alloc:	fn(b: self ref Builder, words: int): int;	# byte offset
	};

	BStruct: adt {
		b:	ref Builder;
		data:	int;
		dwords:	int;
		ptrs:	int;
		nptrs:	int;

		setu8:	fn(s: self ref BStruct, off, v: int);
		setu16:	fn(s: self ref BStruct, off, v: int);
		setu32:	fn(s: self ref BStruct, off, v: int);
		setu64:	fn(s: self ref BStruct, off: int, v: big);
		setbit:	fn(s: self ref BStruct, n, v: int);
		newstruct:	fn(s: self ref BStruct, i, dwords, nptrs: int): ref BStruct;
		newlist:	fn(s: self ref BStruct, i, n, dwords, nptrs: int): array of ref BStruct;
		settext:	fn(s: self ref BStruct, i: int, t: string);
		setdata:	fn(s: self ref BStruct, i: int, d: array of byte);
		settextlist:	fn(s: self ref BStruct, i: int, l: list of string);
		setcap:	fn(s: self ref BStruct, i, idx: int);
		setptr:	fn(s: self ref BStruct, i: int, t: ref BStruct);	# point at a struct already built
	};

	init:	fn();
};
