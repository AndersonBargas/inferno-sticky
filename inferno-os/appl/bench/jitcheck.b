implement Jitcheck;

#
# Exercises the Dis operations the JIT compiles inline and the paths it
# hands back to the interpreter: run it interpreted and compiled
# (echo 1 > /dev/jit) and compare the output line by line.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "string.m";
	str: String;

Jitcheck: module
{
	init:	fn(nil: ref Draw->Context, args: list of string);
};

Item: adt {
	name:	string;
	n:	int;
	next:	cyclic ref Item;
};

Shape: adt {
	pick {
	Circle =>
		r:	int;
	Rect =>
		w, h:	int;
	}
};

fails := 0;

check(what: string, got, want: string)
{
	if(got == want)
		sys->print("ok   %s: %s\n", what, got);
	else{
		sys->print("FAIL %s: %s (want %s)\n", what, got, want);
		fails++;
	}
}

fib(n: int): int
{
	if(n < 2)
		return n;
	return fib(n-1) + fib(n-2);
}

ack(m, n: int): int
{
	if(m == 0)
		return n+1;
	if(n == 0)
		return ack(m-1, 1);
	return ack(m-1, ack(m, n-1));
}

classify(n: int): string
{
	case n {
	0 =>		return "zero";
	1 or 2 =>	return "small";
	3 to 9 =>	return "digit";
	-5 to -1 =>	return "neg";
	* =>		return "other";
	}
}

word(s: string): int
{
	case s {
	"alpha" =>	return 1;
	"beta" =>	return 2;
	"gamma" or "delta" =>	return 3;
	"m" to "p" =>	return 4;
	* =>		return 0;
	}
}

bigcase(b: big): int
{
	case b {
	big 0 =>	return 10;
	big 50 =>	return 20;
	16r100000000 =>	return 30;
	* =>		return 40;
	}
}

area(s: ref Shape): string
{
	pick x := s {
	Circle =>
		return string (314*x.r*x.r);
	Rect =>
		return string (x.w*x.h);
	}
	return "?";
}

catchbounds(a: array of int, i: int): string
{
	{
		return string a[i];
	} exception e {
	"*" =>
		return "caught " + e;
	}
}

catchnil(it: ref Item): string
{
	{
		return it.name;
	} exception e {
	"*" =>
		return "caught " + e;
	}
}

catchraise(n: int): string
{
	{
		if(n > 2)
			raise "too big";
		return "fine";
	} exception e {
	"too*" =>
		return "caught " + e;
	}
}

deepraise(n: int)
{
	if(n == 0)
		raise "bottom";
	deepraise(n-1);
}

catchdeep(): string
{
	{
		deepraise(20);
	} exception e {
	"*" =>
		return "caught " + e;
	}
	return "none";
}

worker(c: chan of int, r: chan of int)
{
	sum := 0;
	for(;;){
		v := <-c;
		if(v < 0)
			break;
		sum += v;
	}
	r <-= sum;
}

altloop(a, b: chan of int, done: chan of string)
{
	na := nb := 0;
	for(n := 0; n < 20; n++)
		alt {
		v := <-a =>
			na += v;
		v := <-b =>
			nb += v;
		}
	done <-= sys->sprint("%d %d", na, nb);
}

Blob: adt
{
	n:	int;
	data:	array of byte;
};

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	str = load String String->PATH;

	# arithmetic and shifts
	x := 7;
	y := -3;
	check("arith", sys->sprint("%d %d %d %d %d %d %d", x+y, x-y, x*y, x/y, x%y, x&y, x|y), "4 10 -21 -2 1 5 -1");
	check("shift", sys->sprint("%d %d %d %d", x<<3, y>>1, x^y, -x), "56 -2 -6 -7");
	n := 5;
	check("shiftvar", sys->sprint("%d %d %d", 1<<n, -256>>n, 16r40000000>>n), "32 -8 33554432");
	b := byte 250;
	b += byte 10;
	c := byte 3;
	check("byte", sys->sprint("%d %d %d %d", int b, int (b*c), int (c<<2), int (byte 200 > byte 100)), "4 12 12 1");
	bb := big 16r7fffffff;
	bb = bb*big 3 + big 5;
	check("big", sys->sprint("%bd %bd %d", bb, bb>>4, int (bb & big 16rff)), "6442450946 402653184 2");

	# loops, branches, calls
	s := 0;
	for(i := 0; i < 1000; i++)
		if(i%3 == 0 || i%5 == 0)
			s += i;
	check("loop", string s, "233168");
	check("fib", string fib(20), "6765");
	d := 0;
	for(j := 20; j > 0; j--)
		d = d*2 + (j & 1);
	check("countdown", string d, "349525");
	# every array must be freed (refcount): 100 MB through an 8 MB heap
	ra: array of byte;
	for(j = 0; j < 100000; j++){
		ra = array[1000] of byte;
		ra[999] = byte j;
	}
	rb: ref Blob;
	for(j = 0; j < 100000; j++)
		rb = ref Blob(j, ra);	# movp of the array, colour + free
	ra = nil;
	for(j = 0; j < 50000; j++)
		rb = ref Blob(j, array[2000] of byte);
	check("refs", string int rb.data[0] + " " + string rb.n, "0 49999");
	check("ack", string ack(2, 3), "9");
	ucount := 0;
	for(i = 0; i < 200; i++)
		if(i > 50 && i <= 120 && i != 99)
			ucount++;
	check("cmp", string ucount, "69");

	# case
	l := "";
	for(i = -6; i < 12; i++)
		l += classify(i)[0:1];
	check("case", l, "onnnnnzssdddddddoo");
	check("casec", sys->sprint("%d%d%d%d%d%d", word("alpha"), word("beta"), word("delta"), word("n"), word("zz"), word("")), "123400");
	check("casel", sys->sprint("%d %d %d %d", bigcase(big 0), bigcase(big 50), bigcase(big 16r100000000), bigcase(big -1)), "10 20 30 40");

	# strings
	t := "hello, wörld ☺";
	nc := 0;
	for(i = 0; i < len t; i++)
		if(t[i] > 127)
			nc++;
	check("string", sys->sprint("%d %d %c %c", len t, nc, t[8], t[len t-1]), "14 2 ö ☺");
	u := t[0:5] + "!" + t[7:];
	u[0] = 'H';
	check("slice", u, "Hello!wörld ☺");
	check("strlib", str->toupper("abc") + " " + string str->toint("42", 10).t0, "ABC 42");
	(nw, wl) := sys->tokenize("a b  c d", " ");
	check("tokenize", sys->sprint("%d %s", nw, hd tl wl), "4 b");

	# arrays
	a := array[10] of int;
	for(i = 0; i < len a; i++)
		a[i] = i*i;
	a2 := a[2:6];
	a2[0] = -1;
	ba := array of byte "bytes";
	ba[0] = byte 'B';
	check("array", sys->sprint("%d %d %d %s", a[2], a[9], len a2, string ba), "-1 81 4 Bytes");
	aa := array[3] of array of int;
	aa[2] = array[] of {7, 8, 9};
	check("arrarr", string aa[2][1], "8");

	# lists and adts
	lst: list of string;
	for(i = 0; i < 5; i++)
		lst = string i :: lst;
	check("list", sys->sprint("%d %s %s", len lst, hd lst, hd tl tl lst), "5 4 2");
	first: ref Item;
	for(i = 0; i < 4; i++)
		first = ref Item("item" + string i, i, first);
	tot := 0;
	for(it := first; it != nil; it = it.next)
		tot += it.n;
	check("adt", sys->sprint("%s %d", first.name, tot), "item3 6");
	tup := (1, "two", big 3);
	(t1, t2, nil) := tup;
	check("tuple", sys->sprint("%d %s", t1, t2), "1 two");
	check("pick", area(ref Shape.Rect(3, 4)) + " " + area(ref Shape.Circle(2)), "12 1256");

	# exceptions
	check("bounds", catchbounds(a, 12), "caught array bounds error");
	check("inbounds", catchbounds(a, 3), "9");
	check("nil", catchnil(nil), "caught dereference of nil");
	check("raise", catchraise(5) + "/" + catchraise(1), "caught too big/fine");
	check("deep", catchdeep(), "caught bottom");

	# processes and channels
	cc := chan of int;
	rc := chan of int;
	spawn worker(cc, rc);
	for(i = 1; i <= 100; i++)
		cc <-= i;
	cc <-= -1;
	check("chan", string <-rc, "5050");
	ca := chan of int;
	cb := chan of int;
	done := chan of string;
	spawn altloop(ca, cb, done);
	for(i = 0; i < 10; i++){
		ca <-= 1;
		cb <-= 2;
	}
	check("alt", <-done, "10 20");

	# a long loop: crosses many scheduling quanta
	k := 0;
	for(i = 0; i < 300000; i++)
		k += i & 7;
	check("quanta", string k, "1050000");

	if(fails == 0)
		sys->print("jitcheck: all ok\n");
	else
		sys->print("jitcheck: %d FAILED\n", fails);
}
