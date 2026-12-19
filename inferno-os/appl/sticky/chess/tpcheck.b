implement Tpcheck;

# test of the Limbo TinyPawn against the C engine:
#	tpcheck weights fens [first [count]]	argmax move and value per FEN
#	tpcheck -p depth fen			perft
include "sys.m";
	sys: Sys;
include "draw.m";
include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;
include "tinypawn.m";
	tp: Tinypawn;
	Pos: import tp;

Tpcheck: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

perft(p: ref Pos, d: int): int
{
	mv := p.legal();
	if(d == 1)
		return len mv;
	n := 0;
	for(i := 0; i < len mv; i++){
		q := p.copy();
		q.make(mv[i]);
		n += perft(q, d-1);
	}
	return n;
}

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	bufio = load Bufio Bufio->PATH;
	tp = load Tinypawn Tinypawn->PATH;
	if(tp == nil){
		sys->print("load tinypawn: %r\n");
		return;
	}
	e := tp->init();
	if(e != nil){
		sys->print("%s\n", e);
		return;
	}
	argv = tl argv;
	if(hd argv == "-p"){
		d := int hd tl argv;
		p := Pos.fen(hd tl tl argv);
		t0 := sys->millisec();
		sys->print("perft %d %d (%d ms)\n", d, perft(p, d), sys->millisec()-t0);
		return;
	}
	t0 := sys->millisec();
	e = tp->loadweights(hd argv);
	if(e != nil){
		sys->print("%s\n", e);
		return;
	}
	sys->print("loaded in %d ms\n", sys->millisec()-t0);
	f := bufio->open(hd tl argv, Bufio->OREAD);
	argv = tl tl argv;
	first := 0;
	count := 1000000;
	if(argv != nil){
		first = int hd argv;
		if(tl argv != nil)
			count = int hd tl argv;
	}
	tot := 0;
	for(k := 0; (s := f.gets('\n')) != nil && k < first+count; k++){
		if(k < first)
			continue;
		if(s[len s-1] == '\n')
			s = s[0:len s-1];
		p := Pos.fen(s);
		(b, c, ep, idx, mv) := tp->encode(p);
		if(len mv < 1){
			sys->print("R %d none\n", k);
			continue;
		}
		t0 = sys->millisec();
		(lg, v) := tp->forward(b, c, ep, idx);
		dt := sys->millisec()-t0;
		tot += dt;
		best := 0;
		for(i := 1; i < len lg; i++)
			if(lg[i] > lg[best])
				best = i;
		sys->print("R %d %s %d %d %d\n", k, tp->uci(mv[best]), int (v*10000.0), int (lg[best]*10000.0), dt);
	}
	sys->print("done %d ms\n", tot);
}
