implement Floattest;

#
# floattest: checks the kernel's double-precision soft-float and the Math
# module (docs/float.md), then times the basic operations.
#
#	floattest	every check, one line each, and a summary
#	floattest -b	also the timings (ns per operation)
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "math.m";
	math: Math;

Floattest: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

fails := 0;
checks := 0;

check(name: string, got, want: string)
{
	checks++;
	if(got == want)
		sys->print("ok   %s = %s\n", name, got);
	else{
		fails++;
		sys->print("FAIL %s = %s, want %s\n", name, got, want);
	}
}

near(name: string, got, want, tol: real)
{
	checks++;
	d := got - want;
	if(d < 0.0)
		d = -d;
	if(d <= tol)
		sys->print("ok   %s = %g\n", name, got);
	else{
		fails++;
		sys->print("FAIL %s = %g, want %g\n", name, got, want);
	}
}

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	math = load Math Math->PATH;
	if(math == nil){
		sys->print("FAIL load Math: %r\n");
		raise "fail:no Math";
	}
	bench := 0;
	if(argv != nil && tl argv != nil && hd tl argv == "-b")
		bench = 1;

	# the Dis real instructions (soft-float in the kernel)
	a := 1.5;
	b := 0.25;
	check("1.5+0.25", sys->sprint("%g", a+b), "1.75");
	check("1.5-0.25", sys->sprint("%g", a-b), "1.25");
	check("1.5*0.25", sys->sprint("%g", a*b), ".375");
	check("1.5/0.25", sys->sprint("%g", a/b), "6");
	check("-1.5", sys->sprint("%g", -a), "-1.5");
	check("1.0/3.0", sys->sprint("%.17g", 1.0/3.0), "0.33333333333333331");
	check("0.1+0.2", sys->sprint("%.17g", 0.1+0.2), "0.30000000000000004");
	check("a<b a>b a==a a!=b", sys->sprint("%d%d%d%d", a<b, a>b, a==a, a!=b), "0111");
	check("int 2.5", sys->sprint("%d", int 2.5), "3");
	check("int -2.5", sys->sprint("%d", int -2.5), "-3");
	check("int 1e9", sys->sprint("%d", int 1.0e9), "1000000000");
	check("big 1e15", sys->sprint("%bd", big 1.0e15), "1000000000000000");
	check("real 7", sys->sprint("%g", real 7), "7");
	check("real big", sys->sprint("%g", real (big 1 << 52)), "4503599627370496");
	check("real \"2.5e-3\"", sys->sprint("%g", real "2.5e-3"), ".0025");
	check("string 1e100", string 1.0e100, "1e+100");
	check("%f", sys->sprint("%f", 3.14159265), "3.141593");
	check("%e", sys->sprint("%e", 12345.678), "1.234568e+04");
	check("%5.2f", sys->sprint("%5.2f", 2.0/3.0), " 0.67");
	x := 1.0;
	for(i := 0; i < 10; i++)
		x *= 10.0;
	check("1e10 by loop", sys->sprint("%g", x), "1e+10");
	y := 1.0e308;
	check("overflow", sys->sprint("%g", y*10.0), "Infinity");
	check("0.0/0.0 NaN", sys->sprint("%d", math->isnan(0.0/(x-x))), "1");
	sr: array of real;
	sr = array[3] of {1.0, 2.0, 3.0};
	check("array of real", sys->sprint("%g", sr[0]+sr[1]+sr[2]), "6");

	# the Math module (fdlibm)
	near("sqrt 2", math->sqrt(2.0), 1.4142135623730951, 0.0);
	near("pow 2 10", math->pow(2.0, 10.0), 1024.0, 0.0);
	near("exp 1", math->exp(1.0), 2.718281828459045, 1e-15);
	near("log 10", math->log(10.0), 2.302585092994046, 1e-15);
	near("sin pi/6", math->sin(math->Pi/6.0), 0.5, 1e-15);
	near("cos pi", math->cos(math->Pi), -1.0, 0.0);
	near("atan2 1 1", math->atan2(1.0, 1.0), math->Pi/4.0, 1e-15);
	near("floor -2.5", math->floor(-2.5), -3.0, 0.0);
	near("fmod 7 3", math->fmod(7.0, 3.0), 1.0, 0.0);
	near("hypot 3 4", math->hypot(3.0, 4.0), 5.0, 0.0);
	near("real \"6.02214076e23\"", real "6.02214076e23", 6.02214076e23, 0.0);
	check("pi %.15g", sys->sprint("%.15g", math->Pi), "3.14159265358979");

	sys->print("%d checks, %d failed\n", checks, fails);

	if(bench){
		n := 100000;
		t0 := sys->millisec();
		s := 0.0;
		for(i = 0; i < n; i++)
			s += 1.000001;
		t1 := sys->millisec();
		p := 1.0;
		for(i = 0; i < n; i++)
			p *= 1.000001;
		t2 := sys->millisec();
		q := 1.0e6;
		for(i = 0; i < n; i++)
			q /= 1.000001;
		t3 := sys->millisec();
		c := 0;
		for(i = 0; i < n; i++)
			if(s > p)
				c++;
		t4 := sys->millisec();
		w := 0;
		for(i = 0; i < n; i++)
			w += int real i;
		t5 := sys->millisec();
		z := 0.0;
		for(i = 0; i < n/10; i++)
			z += math->sin(real i);
		t6 := sys->millisec();
		iw := 0;
		for(i = 0; i < n; i++)
			iw += i;
		t7 := sys->millisec();
		sys->print("bench %d iterations (ns/iteration, loop included):\n", n);
		sys->print("  int add   %d\n", (t7-t6)*1000000/n);
		sys->print("  addf      %d\n", (t1-t0)*1000000/n);
		sys->print("  mulf      %d\n", (t2-t1)*1000000/n);
		sys->print("  divf      %d\n", (t3-t2)*1000000/n);
		sys->print("  bltf      %d\n", (t4-t3)*1000000/n);
		sys->print("  cvtwf+fw  %d\n", (t5-t4)*1000000/n);
		sys->print("  Math->sin %d\n", (t6-t5)*1000000/(n/10));
		if(c+w < 0 || z+s+p+q == 0.0)
			sys->print("\n");
	}
	if(fails)
		raise "fail:errors";
}
