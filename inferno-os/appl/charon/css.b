implement CSS;

# A small CSS engine for Charon, in the spirit of Dillo's: it parses
# style sheets (<style>, <link rel=stylesheet>, style="..."), keeps the
# rules indexed by the rightmost compound selector, and for an element
# (with its ancestors) returns the winning value of each property
# Charon knows how to apply.
#
# Selectors: type, universal, #id, .class, descendant and child
# combinators, :link/:visited (as plain a) and :root.  A selector with
# anything else (attributes, +, ~, :hover, ::before, :not() ...) never
# matches, which is what a browser without that state would do.
# At-rules: @media (screen, min/max-width, orientation,
# prefers-color-scheme), @supports and @layer are entered, @import is
# collected, the rest is skipped.

include "sys.m";
	sys: Sys;
include "string.m";
	S: String;
include "css.m";

Nbucket: con 64;
MAXCOLOR: con 500;	# rules with nothing but a color kept per document: icon sets have thousands
MAXRULES: con 3000;
MAXSHEET: con 256*1024;	# CSS text taken per document

propnames := array[] of {
	("color", Pcolor),
	("background-color", Pbgcolor),
	("display", Pdisplay),
	("visibility", Pvisibility),
	("font-weight", Pfontweight),
	("font-style", Pfontstyle),
	("font-family", Pfontfamily),
	("font-size", Pfontsize),
	("text-align", Ptextalign),
	("text-decoration", Ptextdecoration),
	("text-decoration-line", Ptextdecoration),
	("white-space", Pwhitespace),
	("clip", Pclip),
	("clip-path", Pclip),
};

colornames := array[] of {
	("black", 16r000000), ("silver", 16rC0C0C0), ("gray", 16r808080), ("grey", 16r808080),
	("white", 16rFFFFFF), ("maroon", 16r800000), ("red", 16rFF0000), ("purple", 16r800080),
	("fuchsia", 16rFF00FF), ("magenta", 16rFF00FF), ("green", 16r008000), ("lime", 16r00FF00),
	("olive", 16r808000), ("yellow", 16rFFFF00), ("navy", 16r000080), ("blue", 16r0000FF),
	("teal", 16r008080), ("aqua", 16r00FFFF), ("cyan", 16r00FFFF), ("orange", 16rFFA500),
	("darkgray", 16rA9A9A9), ("darkgrey", 16rA9A9A9), ("dimgray", 16r696969), ("dimgrey", 16r696969),
	("lightgray", 16rD3D3D3), ("lightgrey", 16rD3D3D3), ("gainsboro", 16rDCDCDC),
	("whitesmoke", 16rF5F5F5), ("darkred", 16r8B0000), ("darkblue", 16r00008B),
	("darkgreen", 16r006400), ("brown", 16rA52A2A), ("crimson", 16rDC143C),
	("firebrick", 16rB22222), ("gold", 16rFFD700), ("indigo", 16r4B0082),
	("ivory", 16rFFFFF0), ("khaki", 16rF0E68C), ("lavender", 16rE6E6FA),
	("lightblue", 16rADD8E6), ("lightyellow", 16rFFFFE0), ("midnightblue", 16r191970),
	("orangered", 16rFF4500), ("pink", 16rFFC0CB), ("royalblue", 16r4169E1),
	("salmon", 16rFA8072), ("seagreen", 16r2E8B57), ("skyblue", 16r87CEEB),
	("slategray", 16r708090), ("slategrey", 16r708090), ("steelblue", 16r4682B4),
	("tan", 16rD2B48C), ("tomato", 16rFF6347), ("violet", 16rEE82EE),
	("wheat", 16rF5DEB3), ("beige", 16rF5F5DC), ("coral", 16rFF7F50),
	("darkorange", 16rFF8C00), ("dodgerblue", 16r1E90FF), ("forestgreen", 16r228B22),
	("hotpink", 16rFF69B4), ("aliceblue", 16rF0F8FF), ("ghostwhite", 16rF8F8FF),
	("snow", 16rFFFAFA), ("linen", 16rFAF0E6), ("mintcream", 16rF5FFFA),
	("honeydew", 16rF0FFF0), ("azure", 16rF0FFFF), ("seashell", 16rFFF5EE),
	("floralwhite", 16rFFFAF0), ("oldlace", 16rFDF5E6),
};

init()
{
	sys = load Sys Sys->PATH;
	S = load String String->PATH;
}

Sheet.new(vw: int): ref Sheet
{
	return ref Sheet(vw, 0, 0,
		array[Nbucket] of list of ref Ent,
		array[Nbucket] of list of ref Ent,
		array[Nbucket] of list of ref Ent,
		nil, nil, 0);
}

hash(s: string): int
{
	h := 0;
	for(i := 0; i < len s; i++)
		h = (h*31 + s[i]) & 16r7FFFFFFF;
	return h % Nbucket;
}

tabadd(t: array of list of ref Ent, key: string, r: ref Rule)
{
	h := hash(key);
	for(l := t[h]; l != nil; l = tl l)
		if((hd l).key == key) {
			(hd l).rules = r :: (hd l).rules;
			return;
		}
	t[h] = ref Ent(key, r :: nil) :: t[h];
}

tabget(t: array of list of ref Ent, key: string): list of ref Rule
{
	for(l := t[hash(key)]; l != nil; l = tl l)
		if((hd l).key == key)
			return (hd l).rules;
	return nil;
}

#
# parsing
#

# A sheet is parsed from its bytes, and only the piece in hand (a selector,
# the declarations of a rule) becomes a string: one character past Latin-1
# makes a string take four bytes a character, and a site may send all its
# sheets as one of 300 KB.

# drop the comments, in place; returns the new length
nocomments(t: array of byte, n: int): int
{
	w := 0;
	for(i := 0; i < n; ) {
		if(t[i] == byte '/' && i+1 < n && t[i+1] == byte '*') {
			for(i += 2; i+1 < n && !(t[i] == byte '*' && t[i+1] == byte '/'); i++)
				;
			i += 2;
			t[w++] = byte ' ';
			continue;
		}
		t[w++] = t[i++];
	}
	return w;
}

# index of the brace that closes the block opened just before i
blockend(t: array of byte, i, n: int): int
{
	depth := 1;
	q := 0;
	for(; i < n; i++) {
		c := int t[i];
		if(q) {
			if(c == '\\')
				i++;
			else if(c == q)
				q = 0;
			continue;
		}
		case c {
		'"' or '\'' =>
			q = c;
		'{' =>
			depth++;
		'}' =>
			if(--depth == 0)
				return i;
		}
	}
	return n;
}

Sheet.parse(s: self ref Sheet, text: array of byte)
{
	n := len text;
	if(s.nbytes + n > MAXSHEET)
		n = MAXSHEET - s.nbytes;
	if(n <= 0)
		return;
	s.nbytes += n;
	parseblock(s, text, 0, nocomments(text, n));
}

parseblock(s: ref Sheet, t: array of byte, i, n: int)
{
	while(i < n) {
		# prelude: up to { or ; (for statement at-rules)
		j := i;
		while(j < n && t[j] != byte '{' && t[j] != byte ';' && t[j] != byte '}')
			j++;
		if(j >= n)
			break;
		pre := trim(string t[i:j]);
		if(t[j] == byte '}' || (t[j] == byte ';' && (pre == "" || pre[0] != '@'))) {
			# stray: skip it
			i = j+1;
			continue;
		}
		if(t[j] == byte ';') {
			# @import, @charset, @namespace
			if(S->prefix("@import", pre))
				doimport(s, trim(pre[7:]));
			i = j+1;
			continue;
		}
		b := j+1;
		e := blockend(t, b, n);
		i = e+1;
		if(pre != "" && pre[0] == '@') {
			(kw, rest) := S->splitl(pre, " \t\n(");
			case S->tolower(kw) {
			"@media" =>
				if(mediaok(rest, s.vw))
					parseblock(s, t, b, e);
			"@supports" or "@layer" or "@document" or "@container" =>
				parseblock(s, t, b, e);
			}
			continue;
		}
		decls := parsedecls(string t[b:e]);
		if(decls == nil)
			continue;
		bgonly := coloronly := 1;
		for(dl := decls; dl != nil; dl = tl dl) {
			if((hd dl).prop != Pbgcolor)
				bgonly = 0;
			if((hd dl).prop != Pcolor)
				coloronly = 0;
		}
		for(sl := splitsels(pre); sl != nil; sl = tl sl) {
			(sel, spec) := parsesel(hd sl);
			if(sel == nil)
				continue;
			# only the page's own background is drawn
			if(bgonly && sel.tag != "" && sel.tag != "body" && sel.tag != "html")
				continue;
			if(s.nrules >= MAXRULES || coloronly && s.ncolor >= MAXCOLOR)
				continue;
			s.ncolor += coloronly;
			r := ref Rule(sel, spec, s.nrules++, decls);
			if(sel.id != "")
				tabadd(s.byid, sel.id, r);
			else if(sel.classes != nil)
				tabadd(s.byclass, hd sel.classes, r);
			else if(sel.tag != "")
				tabadd(s.bytag, sel.tag, r);
			else
				s.any = r :: s.any;
		}
	}
}

doimport(s: ref Sheet, a: string)
{
	u := "";
	if(S->prefix("url(", a)) {
		(u, a) = S->splitl(a[4:], ")");
		if(a != nil)
			a = a[1:];
	} else if(a != "" && (a[0] == '"' || a[0] == '\'')) {
		q := a[0];
		(u, a) = S->splitl(a[1:], string q);
		if(a != nil)
			a = a[1:];
	} else
		return;
	u = unquote(trim(u));
	if(u != "" && (trim(a) == "" || mediaok(a, s.vw)))
		s.imports = u :: s.imports;
}

splitsels(t: string): list of string
{
	r: list of string;
	p := 0;
	st := 0;
	for(i := 0; i < len t; i++) {
		case t[i] {
		'(' or '[' =>
			p++;
		')' or ']' =>
			p--;
		',' =>
			if(p == 0) {
				r = trim(t[st:i]) :: r;
				st = i+1;
			}
		}
	}
	r = trim(t[st:]) :: r;
	return r;
}

isname(c: int): int
{
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-' || c == '_' || c >= 16r80;
}

# a complex selector: (rightmost compound, specificity), nil if not supported
parsesel(t: string): (ref Sel, int)
{
	if(t == "")
		return (nil, 0);
	cur: ref Sel;
	spec := 0;
	comb := Cnone;
	i := 0;
	n := len t;
	for(;;) {
		ws := 0;
		while(i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) {
			i++;
			ws = 1;
		}
		if(i >= n)
			break;
		if(t[i] == '>') {
			comb = Cchild;
			i++;
			continue;
		}
		if(t[i] == '+' || t[i] == '~')
			return (nil, 0);
		if(cur != nil && comb == Cnone && ws)
			comb = Cdesc;
		# a compound
		c := ref Sel("", "", nil, Cnone, nil);
		ok := 0;
		while(i < n) {
			ch := t[i];
			if(ch == '*') {
				i++;
				ok = 1;
			} else if(isname(ch)) {
				j := i;
				while(j < n && isname(t[j]))
					j++;
				c.tag = S->tolower(t[i:j]);
				spec += 1;
				i = j;
				ok = 1;
			} else if(ch == '#' || ch == '.') {
				j := i+1;
				while(j < n && isname(t[j]))
					j++;
				if(j == i+1)
					return (nil, 0);
				if(ch == '#') {
					c.id = t[i+1:j];
					spec += 100;
				} else {
					c.classes = t[i+1:j] :: c.classes;
					spec += 10;
				}
				i = j;
				ok = 1;
			} else if(ch == ':') {
				j := i+1;
				if(j < n && t[j] == ':')
					return (nil, 0);	# pseudo-elements
				while(j < n && isname(t[j]))
					j++;
				case S->tolower(t[i+1:j]) {
				"link" or "visited" =>
					spec += 10;
				"root" =>
					c.tag = "html";
					spec += 10;
				* =>
					return (nil, 0);
				}
				i = j;
				ok = 1;
			} else
				break;
		}
		if(!ok)
			return (nil, 0);
		if(cur != nil) {
			if(comb == Cnone)
				return (nil, 0);
			c.comb = comb;
			c.left = cur;
		}
		cur = c;
		comb = Cnone;
	}
	if(comb != Cnone)
		return (nil, 0);
	return (cur, spec);
}

parsedecls(t: string): list of ref Decl
{
	r: list of ref Decl;
	for(dl := splitdecls(t); dl != nil; dl = tl dl) {
		(name, val) := S->splitl(hd dl, ":");
		if(val == nil)
			continue;
		name = S->tolower(trim(name));
		val = trim(val[1:]);
		imp := 0;
		(v, nil) := S->splitr(val, "!");
		if(v != "" && S->tolower(trim(val[len v:])) == "important") {
			imp = 1;
			val = trim(v[0:len v - 1]);
		}
		val = S->tolower(val);
		if(name == "font") {
			r = fontshorthand(val, imp, r);
			continue;
		}
		if(name == "background") {
			for(wl := words(val); wl != nil; wl = tl wl)
				if(color(hd wl) >= 0) {
					r = ref Decl(Pbgcolor, hd wl, imp) :: r;
					break;
				}
			continue;
		}
		for(k := 0; k < len propnames; k++) {
			(pn, p) := propnames[k];
			if(pn == name) {
				r = ref Decl(p, val, imp) :: r;
				break;
			}
		}
	}
	# back in source order, so a later declaration wins in apply()
	o: list of ref Decl;
	for(; r != nil; r = tl r)
		o = hd r :: o;
	return o;
}

fontshorthand(v: string, imp: int, r: list of ref Decl): list of ref Decl
{
	wl := words(v);
	for(; wl != nil; wl = tl wl) {
		w := hd wl;
		case w {
		"italic" or "oblique" =>
			r = ref Decl(Pfontstyle, w, imp) :: r;
		"bold" or "bolder" or "600" or "700" or "800" or "900" =>
			r = ref Decl(Pfontweight, w, imp) :: r;
		* =>
			if(w != "" && (w[0] >= '0' && w[0] <= '9' || S->prefix("x", w) || w == "small" || w == "medium" || w == "large" || w == "smaller" || w == "larger")) {
				(sz, nil) := S->splitl(w, "/");
				if(fontsize(sz, 2) >= 0) {
					r = ref Decl(Pfontsize, sz, imp) :: r;
					# the rest is the family
					fam := "";
					for(wl = tl wl; wl != nil; wl = tl wl)
						fam += " " + hd wl;
					r = ref Decl(Pfontfamily, trim(fam), imp) :: r;
					return r;
				}
			}
		}
	}
	return r;
}

splitdecls(t: string): list of string
{
	r: list of string;
	p := 0;
	q := 0;
	st := 0;
	for(i := 0; i < len t; i++) {
		c := t[i];
		if(q) {
			if(c == q)
				q = 0;
			continue;
		}
		case c {
		'"' or '\'' =>
			q = c;
		'(' =>
			p++;
		')' =>
			p--;
		';' =>
			if(p == 0) {
				r = t[st:i] :: r;
				st = i+1;
			}
		}
	}
	if(st < len t)
		r = t[st:] :: r;
	return r;
}

words(v: string): list of string
{
	r: list of string;
	(nil, l) := sys->tokenize(v, " \t\n,");
	for(; l != nil; l = tl l)
		r = hd l :: r;
	# back in order
	o: list of string;
	for(; r != nil; r = tl r)
		o = hd r :: o;
	return o;
}

trim(s: string): string
{
	i := 0;
	j := len s;
	while(i < j && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
		i++;
	while(j > i && (s[j-1] == ' ' || s[j-1] == '\t' || s[j-1] == '\n' || s[j-1] == '\r'))
		j--;
	return s[i:j];
}

unquote(s: string): string
{
	if(len s >= 2 && (s[0] == '"' || s[0] == '\'') && s[len s - 1] == s[0])
		return s[1:len s - 1];
	return s;
}

#
# @media
#

mediaok(media: string, vw: int): int
{
	media = S->tolower(trim(media));
	if(media == "")
		return 1;
	(nil, ql) := sys->tokenize(media, ",");
	for(; ql != nil; ql = tl ql)
		if(queryok(trim(hd ql), vw))
			return 1;
	return 0;
}

queryok(q: string, vw: int): int
{
	neg := 0;
	if(S->prefix("not ", q)) {
		neg = 1;
		q = trim(q[4:]);
	} else if(S->prefix("only ", q))
		q = trim(q[5:]);
	ok := 1;
	while(q != "" && ok) {
		if(q[0] == '(') {
			(f, rest) := S->splitl(q[1:], ")");
			ok = featureok(trim(f), vw);
			if(rest == nil)
				break;
			q = trim(rest[1:]);
		} else {
			(w, rest) := S->splitl(q, " \t(");
			case w {
			"all" or "screen" or "and" =>
				;
			* =>
				ok = 0;
			}
			q = trim(rest);
		}
	}
	if(neg)
		return !ok;
	return ok;
}

featureok(f: string, vw: int): int
{
	(name, v) := S->splitl(f, ":");
	name = trim(name);
	if(v != nil)
		v = trim(v[1:]);
	case name {
	"min-width" =>
		return vw >= length(v);
	"max-width" =>
		return vw <= length(v);
	"orientation" =>
		return v == "landscape";
	"prefers-color-scheme" =>
		return v == "light";
	"color" or "hover" or "pointer" or "any-pointer" or "any-hover" =>
		return v != "none";
	"prefers-reduced-motion" =>
		return v == "reduce";
	}
	return 0;
}

# a length in pixels (16px to the em)
length(v: string): int
{
	(n, u) := num(v);
	case u {
	"em" or "rem" =>
		return n*16/100;
	}
	return n/100;
}

# (value*100, unit)
num(v: string): (int, string)
{
	n := 0;
	frac := 0;
	d := 0;
	i := 0;
	for(; i < len v; i++) {
		c := v[i];
		if(c >= '0' && c <= '9') {
			if(frac) {
				if(d < 2) {
					n = n*10 + c - '0';
					d++;
				}
			} else
				n = n*10 + c - '0';
		} else if(c == '.' && !frac)
			frac = 1;
		else
			break;
	}
	for(; d < 2; d++)
		n *= 10;
	return (n, trim(v[i:]));
}

#
# values
#

color(v: string): int
{
	v = trim(v);
	if(v == "")
		return -1;
	if(v[0] == '#') {
		h := v[1:];
		(x, rest) := S->toint(h, 16);
		if(rest != "")
			return -1;
		case len h {
		3 or 4 =>
			if(len h == 4)
				x >>= 4;
			r := (x>>8)&15;
			g := (x>>4)&15;
			b := x&15;
			return (r*17)<<16 | (g*17)<<8 | b*17;
		6 =>
			return x;
		8 =>
			return (x>>8) & 16rFFFFFF;
		}
		return -1;
	}
	if(S->prefix("rgb", v)) {
		(nil, a) := S->splitl(v, "(");
		if(a == nil)
			return -1;
		(a, nil) = S->splitl(a[1:], ")");
		(nil, l) := sys->tokenize(a, " ,/");
		c := array[4] of {* => 255};
		for(k := 0; k < 4 && l != nil; l = tl l) {
			(n, u) := num(hd l);
			if(u == "%")
				n = n*255/10000;
			else
				n /= 100;
			if(k == 3 && u != "%")
				n = (n*255);	# alpha 0..1: only 0 matters
			c[k++] = n;
		}
		if(c[3] == 0)
			return -1;	# transparent
		return (c[0]&255)<<16 | (c[1]&255)<<8 | c[2]&255;
	}
	for(k := 0; k < len colornames; k++) {
		(n, c) := colornames[k];
		if(n == v)
			return c;
	}
	return -1;
}

fontsize(v: string, cur: int): int
{
	case v {
	"xx-small" or "x-small" =>
		return 0;
	"small" =>
		return 1;
	"medium" =>
		return 2;
	"large" =>
		return 3;
	"x-large" or "xx-large" or "xxx-large" =>
		return 4;
	"smaller" =>
		return clamp(cur-1);
	"larger" =>
		return clamp(cur+1);
	}
	(n, u) := num(v);
	if(n == 0 && (v == "" || v[0] != '0'))
		return -1;
	px: int;
	case u {
	"px" =>
		px = n/100;
	"pt" =>
		px = n*4/300;
	"em" or "rem" =>
		if(u == "em")
			return relsize(n, cur);
		px = n*16/100;
	"%" =>
		return relsize(n/100, cur);
	* =>
		return -1;
	}
	if(px < 11)
		return 0;
	if(px < 14)
		return 1;
	if(px < 19)
		return 2;
	if(px < 26)
		return 3;
	return 4;
}

# a size relative to the current one, pct of it
relsize(pct, cur: int): int
{
	if(pct >= 175)
		return clamp(cur+2);
	if(pct >= 115)
		return clamp(cur+1);
	if(pct <= 60)
		return clamp(cur-2);
	if(pct <= 88)
		return clamp(cur-1);
	return cur;
}

clamp(n: int): int
{
	if(n < 0)
		return 0;
	if(n > 4)
		return 4;
	return n;
}

#
# matching and the cascade
#

compoundok(c: ref Sel, e: ref Elem): int
{
	if(c.tag != "" && c.tag != e.tag)
		return 0;
	if(c.id != "" && c.id != e.id)
		return 0;
	for(cl := c.classes; cl != nil; cl = tl cl) {
		found := 0;
		for(el := e.classes; el != nil; el = tl el)
			if(hd el == hd cl) {
				found = 1;
				break;
			}
		if(!found)
			return 0;
	}
	return 1;
}

# does the selector ending in c match the element at the head of path?
selok(c: ref Sel, path: list of ref Elem): int
{
	if(path == nil || !compoundok(c, hd path))
		return 0;
	if(c.left == nil)
		return 1;
	if(c.comb == Cchild)
		return selok(c.left, tl path);
	for(p := tl path; p != nil; p = tl p)
		if(selok(c.left, p))
			return 1;
	return 0;
}

Best: adt {
	val:	string;
	imp:	int;
	spec:	int;
	order:	int;
};

Sheet.match(s: self ref Sheet, path: list of ref Elem, inline: string): array of string
{
	best := array[Nprops] of ref Best;
	if(path != nil) {
		e := hd path;
		consider(best, s.any, path);
		if(e.tag != "")
			consider(best, tabget(s.bytag, e.tag), path);
		if(e.id != "")
			consider(best, tabget(s.byid, e.id), path);
		for(cl := e.classes; cl != nil; cl = tl cl)
			consider(best, tabget(s.byclass, hd cl), path);
	}
	if(inline != "") {
		r := ref Rule(nil, 10000, 16r7FFFFFFF, parsedecls(S->tolower(inline)));
		apply(best, r);
	}
	res: array of string;
	for(i := 0; i < Nprops; i++)
		if(best[i] != nil) {
			if(res == nil)
				res = array[Nprops] of string;
			res[i] = best[i].val;
		}
	return res;
}

consider(best: array of ref Best, rl: list of ref Rule, path: list of ref Elem)
{
	for(; rl != nil; rl = tl rl) {
		r := hd rl;
		if(selok(r.sel, path))
			apply(best, r);
	}
}

apply(best: array of ref Best, r: ref Rule)
{
	for(dl := r.decls; dl != nil; dl = tl dl) {
		d := hd dl;
		b := best[d.prop];
		if(b == nil || d.important > b.imp ||
		   d.important == b.imp && (r.spec > b.spec || r.spec == b.spec && r.order >= b.order))
			best[d.prop] = ref Best(d.val, d.important, r.spec, r.order);
	}
}
