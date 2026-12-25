CSS: module
{
	PATH: con "/dis/charon/css.dis";

	# The properties Charon applies (see build.b:/applycss).  Values are
	# kept as the lowercase text of the declaration; match() returns
	# the winner of the cascade for each one, or nil.
	Pcolor, Pbgcolor, Pdisplay, Pvisibility,
	Pfontweight, Pfontstyle, Pfontfamily, Pfontsize,
	Ptextalign, Ptextdecoration, Pwhitespace, Pclip,
	Nprops: con iota;

	# an element as the selectors see it
	Elem: adt {
		tag:	string;		# lowercase
		id:	string;
		classes:	list of string;
	};

	Rule: adt {
		sel:	ref Sel;	# the rightmost compound
		spec:	int;
		order:	int;
		decls:	list of ref Decl;
	};

	Sel: adt {
		tag:	string;		# "" for any
		id:	string;
		classes:	list of string;
		comb:	int;		# how this one relates to left: Cdesc, Cchild
		left:	ref Sel;
	};
	Cnone, Cdesc, Cchild: con iota;

	Decl: adt {
		prop:	int;
		val:	string;
		important:	int;
	};

	Ent: adt {
		key:	string;
		rules:	list of ref Rule;
	};

	Sheet: adt {
		vw:	int;		# viewport width for @media, in pixels
		nrules:	int;
		ncolor:	int;		# of them, those that only set a color
		byid:	array of list of ref Ent;
		byclass:	array of list of ref Ent;
		bytag:	array of list of ref Ent;
		any:	list of ref Rule;
		imports:	list of string;	# @import URLs, for the caller to fetch
		nbytes:	int;		# CSS text parsed so far

		new:	fn(vw: int): ref Sheet;
		parse:	fn(s: self ref Sheet, text: array of byte);	# overwrites text
		match:	fn(s: self ref Sheet, path: list of ref Elem, inline: string): array of string;
	};

	init:	fn();
	mediaok:	fn(media: string, vw: int): int;
	color:	fn(v: string): int;	# 16rRRGGBB, or -1
	# a font size for Charon's five sizes (0 tiny .. 4 very large) from
	# the value and the current size; -1 if not understood
	fontsize:	fn(v: string, cur: int): int;
};
