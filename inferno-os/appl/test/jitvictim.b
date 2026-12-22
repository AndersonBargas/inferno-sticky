implement Jitvictim;

#
# What jitfault.b loads over and over while the JIT is made to run out
# of memory: exported functions whose frames hold pointers (a type
# initialiser and destructor each), case tables, exception handlers and
# calls inside the module.  It loads nothing itself, so each load
# compiles this module and no other.
#

Jitvictim: module
{
	run:	fn(n: int): string;
	classify:	fn(n: int): string;
	word:	fn(s: string): int;
	sum:	fn(l: list of int): int;
	guard:	fn(a: array of int, i: int): string;
	chain:	fn(n: int): string;
};

Node: adt {
	name:	string;
	n:	int;
	next:	cyclic ref Node;
};

classify(n: int): string
{
	case n {
	0 =>		return "zero";
	1 or 2 =>	return "small";
	3 to 9 =>	return "digit";
	* =>		return "other";
	}
}

word(s: string): int
{
	case s {
	"alpha" =>	return 1;
	"beta" =>	return 2;
	"gamma" or "delta" =>	return 3;
	* =>		return 0;
	}
}

sum(l: list of int): int
{
	t := 0;
	for(; l != nil; l = tl l)
		t += hd l;
	return t;
}

guard(a: array of int, i: int): string
{
	{
		return string a[i];
	} exception e {
	"*" =>
		return "caught " + e;
	}
}

chain(n: int): string
{
	first: ref Node;
	for(i := 0; i < n; i++)
		first = ref Node("n" + string i, i, first);
	s := "";
	t := 0;
	for(p := first; p != nil; p = p.next){
		s += p.name;
		t += p.n;
	}
	return s + "=" + string t;
}

deep(n: int)
{
	if(n == 0)
		raise "bottom";
	deep(n-1);
}

run(n: int): string
{
	l: list of int;
	for(i := 0; i < n; i++)
		l = i :: l;
	r := classify(n) + " " + string word("beta") + " " + string sum(l) + " " + chain(3);
	{
		deep(10);
	} exception e {
	"*" =>
		r += " " + e;
	}
	return r;
}
