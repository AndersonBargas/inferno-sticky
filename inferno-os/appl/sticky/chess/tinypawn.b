implement Tinypawn;

#
# TinyPawn in Limbo: the position code of engine/chess_pos.c and the
# int8 inference of engine/pawn_int8.c (its portable path), from
# https://github.com/Xtardy/tinypawn, MIT licence:
#
#	Copyright (c) 2026 Xavier Tardy
#	Copyright (c) 2026 Deven Joshi (pawn: model architecture and
#	training code this project is derived from)
#
# The full notice is in NOTICE beside this file.  The integer arithmetic
# is the C engine's, operation for operation; the few float steps
# (norms, scales, the small GAB and value MLPs) run in Limbo's real
# (IEEE double) instead of float, so a score can differ from the C
# engine's in the last bits and, very rarely, a near tie can pick the
# other move.
#
# Model: david.bin (0.88M parameters, D=96, 8 blocks, 4 heads), the
# blob read whole into memory.  Its int8 weights are kept "shifted"
# (v^0x80, an unsigned byte v+128), which is how Limbo reads a byte
# anyway: a dot product is then sum(a'b') - 128(Sa+Sb) - 16384n.
#

include "sys.m";
	sys: Sys;
include "math.m";
	math: Math;
include "qmat.m";
	qmat: Qmat;	# the products in C (libinterp/qmat.c), when the kernel has it
include "tinypawn.m";

# ---------------------------------------------------------------- position

knr, knf, kgr, kgf, ror, rof, bir, bif: array of int;
castlekeep: array of int;

at(r, f: int): int
{
	if(r < 0 || r > 7 || f < 0 || f > 7)
		return -1;
	return r*8+f;
}

mfrom(m: int): int
{
	return m & 63;
}

mto(m: int): int
{
	return (m>>6) & 63;
}

mpromo(m: int): int
{
	return m>>12;
}

Pos.start(): ref Pos
{
	return Pos.fen(STARTFEN);
}

Pos.fen(s: string): ref Pos
{
	p := ref Pos(array[64] of {* => 0}, 0, 0, -1, 0, 1);
	r := 7;
	f := 0;
	i := 0;
	for(; i < len s && s[i] != ' '; i++){
		c := s[i];
		if(c == '/'){
			r--;
			f = 0;
			continue;
		}
		if(c >= '1' && c <= '8'){
			f += c-'0';
			continue;
		}
		ty := 0;
		col := 0;
		for(k := 0; k < 6; k++){
			if(c == "pnbrqk"[k]){
				ty = k+1;
				col = BLACK;
			}
			if(c == "PNBRQK"[k])
				ty = k+1;
		}
		if(ty == 0 || r < 0 || f > 7)
			return nil;
		p.sq[r*8+f++] = ty | col;
	}
	(n, fl) := sys->tokenize(s[i:], " ");
	if(n < 2)
		return nil;
	p.stm = hd fl == "b";
	fl = tl fl;
	for(c := hd fl; c != nil; c = c[1:])
		case c[0] {
		'K' =>	p.castle |= 1;
		'Q' =>	p.castle |= 2;
		'k' =>	p.castle |= 4;
		'q' =>	p.castle |= 8;
		}
	fl = tl fl;
	if(fl != nil){
		e := hd fl;
		if(len e == 2 && e[0] >= 'a' && e[0] <= 'h' && e[1] >= '1' && e[1] <= '8')
			p.ep = (e[1]-'1')*8 + e[0]-'a';
		fl = tl fl;
	}
	if(fl != nil){
		p.half = int hd fl;
		if(p.half > 255)
			p.half = 255;
		fl = tl fl;
	}
	if(fl != nil && int hd fl > 0)
		p.full = int hd fl;
	# only rights whose king and rook are in place
	if(p.sq[4] != KING)
		p.castle &= ~3;
	if(p.sq[7] != ROOK)
		p.castle &= ~1;
	if(p.sq[0] != ROOK)
		p.castle &= ~2;
	if(p.sq[60] != (KING|BLACK))
		p.castle &= ~12;
	if(p.sq[63] != (ROOK|BLACK))
		p.castle &= ~4;
	if(p.sq[56] != (ROOK|BLACK))
		p.castle &= ~8;
	return p;
}

Pos.copy(p: self ref Pos): ref Pos
{
	q := ref *p;
	q.sq = array[64] of int;
	q.sq[0:] = p.sq;
	return q;
}

# is square s attacked by side col?
attacked(p: ref Pos, s, col: int): int
{
	r := s>>3;
	f := s&7;
	cb := 0;
	pr := r-1;
	if(col){
		cb = BLACK;
		pr = r+1;
	}
	for(df := -1; df <= 1; df += 2){
		t := at(pr, f+df);
		if(t >= 0 && p.sq[t] == (PAWN|cb))
			return 1;
	}
	for(i := 0; i < 8; i++){
		t := at(r+knr[i], f+knf[i]);
		if(t >= 0 && p.sq[t] == (KNIGHT|cb))
			return 1;
		t = at(r+kgr[i], f+kgf[i]);
		if(t >= 0 && p.sq[t] == (KING|cb))
			return 1;
	}
	for(i = 0; i < 4; i++)
		for(k := 0; k < 2; k++){
			(dr, dff, slider) := (ror[i], rof[i], ROOK);
			if(k)
				(dr, dff, slider) = (bir[i], bif[i], BISHOP);
			rr := r+dr;
			ff := f+dff;
			for(t := at(rr, ff); t >= 0; t = at(rr, ff)){
				pc := p.sq[t];
				if(pc){
					if((pc>>3) == col && ((pc&7) == QUEEN || (pc&7) == slider))
						return 1;
					break;
				}
				rr += dr;
				ff += dff;
			}
		}
	return 0;
}

kingsq(p: ref Pos, col: int): int
{
	k := KING;
	if(col)
		k |= BLACK;
	for(s := 0; s < 64; s++)
		if(p.sq[s] == k)
			return s;
	return -1;
}

Pos.incheck(p: self ref Pos): int
{
	k := kingsq(p, p.stm);
	return k >= 0 && attacked(p, k, !p.stm);
}

Pos.make(p: self ref Pos, m: int)
{
	fr := m & 63;
	t := (m>>6) & 63;
	pr := m>>12;
	pc := p.sq[fr];
	cb := 0;
	if(p.stm)
		cb = BLACK;
	cap := p.sq[t] != 0;
	ep := -1;
	if((pc&7) == PAWN){
		if(t == p.ep && !cap){	# en passant
			if(p.stm)
				p.sq[t+8] = 0;
			else
				p.sq[t-8] = 0;
		}
		if(t-fr == 16 || fr-t == 16)
			ep = (fr+t)/2;
	}
	if(pr)
		p.sq[t] = pr|cb;
	else
		p.sq[t] = pc;
	p.sq[fr] = 0;
	if((pc&7) == KING && (t-fr == 2 || fr-t == 2)){	# castling: the rook too
		(rf, rt) := (fr-4, fr-1);
		if(t > fr)
			(rf, rt) = (fr+3, fr+1);
		p.sq[rt] = p.sq[rf];
		p.sq[rf] = 0;
	}
	p.castle &= castlekeep[fr] & castlekeep[t];
	if((pc&7) == PAWN || cap)
		p.half = 0;
	else if(p.half < 255)
		p.half++;
	if(p.stm)
		p.full++;
	p.ep = ep;
	p.stm ^= 1;
}

pseudo(p: ref Pos, o: array of int): int
{
	n := 0;
	me := p.stm;
	(cb, up, start, last) := (0, 1, 1, 7);
	if(me)
		(cb, up, start, last) = (BLACK, -1, 6, 0);
	for(s := 0; s < 64; s++){
		pc := p.sq[s];
		if(pc == 0 || (pc>>3) != me)
			continue;
		r := s>>3;
		f := s&7;
		ty := pc&7;
		case ty {
		PAWN =>
			t := at(r+up, f);
			if(t >= 0 && p.sq[t] == 0){
				if((t>>3) == last){
					for(q := QUEEN; q >= KNIGHT; q--)
						o[n++] = s | t<<6 | q<<12;
				}else{
					o[n++] = s | t<<6;
					t2 := at(r+2*up, f);
					if(r == start && p.sq[t2] == 0)
						o[n++] = s | t2<<6;
				}
			}
			for(df := -1; df <= 1; df += 2){
				t = at(r+up, f+df);
				if(t < 0)
					continue;
				if((p.sq[t] && (p.sq[t]>>3) != me) || t == p.ep){
					if((t>>3) == last){
						for(q := QUEEN; q >= KNIGHT; q--)
							o[n++] = s | t<<6 | q<<12;
					}else
						o[n++] = s | t<<6;
				}
			}
		KNIGHT or KING =>
			(dr, dff) := (knr, knf);
			if(ty == KING)
				(dr, dff) = (kgr, kgf);
			for(i := 0; i < 8; i++){
				t := at(r+dr[i], f+dff[i]);
				if(t >= 0 && (p.sq[t] == 0 || (p.sq[t]>>3) != me))
					o[n++] = s | t<<6;
			}
		* =>
			for(k := 0; k < 2; k++){
				if((k == 0 && ty == BISHOP) || (k == 1 && ty == ROOK))
					continue;
				for(i := 0; i < 4; i++){
					(dr, dff) := (ror[i], rof[i]);
					if(k)
						(dr, dff) = (bir[i], bif[i]);
					rr := r+dr;
					ff := f+dff;
					for(t := at(rr, ff); t >= 0; t = at(rr, ff)){
						if(p.sq[t]){
							if((p.sq[t]>>3) != me)
								o[n++] = s | t<<6;
							break;
						}
						o[n++] = s | t<<6;
						rr += dr;
						ff += dff;
					}
				}
			}
		}
	}
	# castling: empty squares, not in check, the crossed square not attacked
	ks := 4;
	if(me)
		ks = 60;
	if(p.sq[ks] == (KING|cb) && !attacked(p, ks, !me)){
		(kside, qside) := (1, 2);
		if(me)
			(kside, qside) = (4, 8);
		if((p.castle & kside) && p.sq[ks+1] == 0 && p.sq[ks+2] == 0 && !attacked(p, ks+1, !me))
			o[n++] = ks | (ks+2)<<6;
		if((p.castle & qside) && p.sq[ks-1] == 0 && p.sq[ks-2] == 0 && p.sq[ks-3] == 0 &&
		   !attacked(p, ks-1, !me))
			o[n++] = ks | (ks-2)<<6;
	}
	return n;
}

Pos.legal(p: self ref Pos): array of int
{
	ps := array[256] of int;
	n := pseudo(p, ps);
	k := 0;
	q := ref Pos(array[64] of int, 0, 0, 0, 0, 0);
	for(i := 0; i < n; i++){
		q.sq[0:] = p.sq;
		(q.stm, q.castle, q.ep, q.half, q.full) = (p.stm, p.castle, p.ep, p.half, p.full);
		q.make(ps[i]);
		kq := kingsq(q, p.stm);
		if(kq >= 0 && !attacked(q, kq, q.stm))
			ps[k++] = ps[i];
	}
	return ps[0:k];
}

# is there a legal en passant capture?
eplegal(p: ref Pos): int
{
	if(p.ep < 0)
		return 0;
	mv := p.legal();
	for(i := 0; i < len mv; i++)
		if(mto(mv[i]) == p.ep && (p.sq[mfrom(mv[i])]&7) == PAWN)
			return 1;
	return 0;
}

Pos.tofen(p: self ref Pos): string
{
	s := "";
	for(r := 7; r >= 0; r--){
		e := 0;
		for(f := 0; f < 8; f++){
			pc := p.sq[r*8+f];
			if(pc == 0){
				e++;
				continue;
			}
			if(e)
				s[len s] = '0'+e;
			e = 0;
			if(pc & BLACK)
				s[len s] = " pnbrqk"[pc&7];
			else
				s[len s] = " PNBRQK"[pc&7];
		}
		if(e)
			s[len s] = '0'+e;
		if(r)
			s += "/";
	}
	s += " "+"wb"[p.stm:p.stm+1]+" ";
	c := "";
	if(p.castle & 1) c += "K";
	if(p.castle & 2) c += "Q";
	if(p.castle & 4) c += "k";
	if(p.castle & 8) c += "q";
	if(c == nil)
		c = "-";
	ep := "-";
	if(eplegal(p))
		ep = sys->sprint("%c%c", 'a'+(p.ep&7), '1'+(p.ep>>3));
	return sys->sprint("%s %s %s %d %d", s, c, ep, p.half, p.full);
}

uci(m: int): string
{
	fr := mfrom(m);
	t := mto(m);
	s := sys->sprint("%c%c%c%c", 'a'+(fr&7), '1'+(fr>>3), 'a'+(t&7), '1'+(t>>3));
	if(mpromo(m))
		s[4] = " pnbrq"[mpromo(m)];
	return s;
}

Pos.find(p: self ref Pos, u: string): int
{
	mv := p.legal();
	for(i := 0; i < len mv; i++)
		if(uci(mv[i]) == u || (mpromo(mv[i]) == QUEEN && uci(mv[i]) == u+"q"))
			return mv[i];
	return -1;
}

Pos.hash(p: self ref Pos): int
{
	h := int 16r811c9dc5;
	for(s := 0; s < 64; s++)
		h = (h ^ p.sq[s]) * 16777619;
	h = (h ^ p.stm) * 16777619;
	h = (h ^ p.castle) * 16777619;
	e := 255;
	if(eplegal(p))
		e = p.ep;
	h = (h ^ e) * 16777619;
	return h;
}

# the network's input: seen from the side to move, queen promotions only
encode(p: ref Pos): (array of int, int, int, array of int, array of int)
{
	fl := 0;
	if(p.stm)
		fl = 56;
	bd := array[64] of int;
	for(s := 0; s < 64; s++){
		pc := p.sq[s];
		v := 0;
		if(pc){
			v = pc&7;
			if((pc>>3) != p.stm)
				v += 6;
		}
		bd[s^fl] = v;
	}
	c := p.castle;
	if(p.stm)
		c = ((c>>2)&3) | ((c&3)<<2);
	e := 0;
	if(eplegal(p))
		e = (p.ep&7)+1;
	mv := p.legal();
	idx := array[len mv] of int;
	k := 0;
	for(i := 0; i < len mv; i++){
		if(mpromo(mv[i]) && mpromo(mv[i]) != QUEEN)
			continue;
		idx[k] = (mfrom(mv[i])^fl)*64 + (mto(mv[i])^fl);
		mv[k++] = mv[i];
	}
	return (bd, c, e, idx[0:k], mv[0:k]);
}

# ---------------------------------------------------------------- model

D:	con 96;		# width
L:	con 8;		# blocks
H:	con 4;		# heads
HD:	con D/H;
HID:	con 192;	# MLP
GP:	con 4;		# GAB: groups, hidden, templates, fixed masks
GH:	con 32;
GT:	con 16;
NF:	con 4;
GZ:	con GT+NF;
PD:	con 32;		# policy head
VD:	con 8;		# value head
NREL:	con 225;	# relative templates, 15x15
NPIECE:	con 13;
NCASTLE:	con 16;
NEP:	con 9;
MAGIC:	con 16r31575054;	# "TPW1"
RES_BASE:	con 1.0/256.0;
EPS:	con 1e-5;
EPS_RMS:	con 1.1920929e-7;

Lin: adt {
	w:	int;		# rows in B, shifted bytes, row after row
	rows:	int;
	n:	int;
	s:	array of real;	# per-row scale
	b:	array of real;	# per-row bias, or nil
	sum:	array of int;	# row sums of the signed weights
};

Blk: adt {
	sc:	array of real;	# s_y1 s_q s_k s_v s_a s_y2 s_h, attention and MLP growth
	n1, qn, kn, gn1w, gn1b, gn2w, gn2b, n2:	array of real;
	qkv, gc, gm, proj, up, down:	ref Lin;
};

Rq: adt {
	m:	int;
	pre:	int;
	post:	int;
};

B:	array of byte;
cur:	int;
gsc, piece, square, castlee, epe, norm:	array of real;
tmpl, pql, pkl, v1, v2, v3:	ref Lin;
blk:	array of ref Blk;

# workspace
x:	array of int;		# [64][D] residual: value = x * 2^ex[t] * RES_BASE
ex:	array of int;
Y:	array of byte;		# [64][D] a normalized row, shifted
ysum:	array of int;
yr:	array of Rq;
nq:	array of int;
nmul:	real;
qb, kb, ao:	array of byte;	# [64][D] q, k, attention output, shifted
qsum, ksum:	array of int;	# [64][H]
vt:	array of byte;		# [D][64] v transposed, shifted
asum:	array of int;
hb:	array of byte;		# [64][HID] MLP hidden, shifted
hsum:	array of int;
mm:	array of int;		# matmul results [64][rows]
tq:	array of int;		# [H][NREL+1] block templates, Q8
fx:	array of int;		# [H][NF+1] fixed mask coefficients, Q8
board:	array of int;
code:	array of int;
rj:	array of int;
# scratch of block() and forward(), allocated once: a pass allocates
# nothing but the logits
qkf, gabz, gabg, cs, gabc, emb, embnw, fp, vf, h2:	array of real;
coef, sc8, pq:	array of int;
rv, rp, rg, ru:	array of Rq;
pqk:	array of array of int;
pqks:	array of array of real;

EXH, EXL, SIG, losdr, losdf:	array of int;

init(): string
{
	sys = load Sys Sys->PATH;
	math = load Math Math->PATH;
	if(math == nil)
		return sys->sprint("cannot load %s: %r", Math->PATH);
	qmat = load Qmat Qmat->PATH;
	knr = array[] of {1, 2, 2, 1, -1, -2, -2, -1};
	knf = array[] of {2, 1, -1, -2, -2, -1, 1, 2};
	kgr = array[] of {1, 1, 0, -1, -1, -1, 0, 1};
	kgf = array[] of {0, 1, 1, 1, 0, -1, -1, -1};
	ror = array[] of {1, -1, 0, 0};
	rof = array[] of {0, 0, 1, -1};
	bir = array[] of {1, 1, -1, -1};
	bif = array[] of {1, -1, 1, -1};
	castlekeep = array[64] of {* => 16rF};
	castlekeep[0] = 16rF^2;
	castlekeep[4] = 16rF^3;
	castlekeep[7] = 16rF^1;
	castlekeep[56] = 16rF^8;
	castlekeep[60] = 16rF^12;
	castlekeep[63] = 16rF^4;
	losdr = array[] of {0, 0, 1, -1, 1, 1, -1, -1};
	losdf = array[] of {1, -1, 0, 0, 1, -1, 1, -1};

	# exp(-x/256) in Q15 = EXH[x>>6]*EXL[x&63]>>15, and a Q15 sigmoid on
	# [-8, 8) in steps of 1/16: the C engine's frozen tables
	EXH = array[] of {32767,25520,19875,15479,12055,9388,7312,5694,4435,3454,2690,2095,1631,1271,990,771,600,467,364,283,221,172,134,104,81,63,49,38,30,23,18,14,11,9,7,5,4,3,2,2,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
	EXL = array[] of {32767,32640,32513,32386,32260,32134,32009,31884,31760,31636,31513,31390,31267,31146,31024,30903,30783,30663,30543,30424,30305,30187,30070,29952,29836,29719,29603,29488,29373,29259,29144,29031,28918,28805,28693,28581,28469,28358,28248,28138,28028,27919,27810,27701,27593,27486,27379,27272,27166,27060,26954,26849,26744,26640,26536,26433,26330,26227,26125,26023,25922,25821,25720,25620};
	SIG = array[] of {11,12,12,13,14,15,16,17,18,19,21,22,23,25,26,28,30,32,34,36,38,41,43,46,49,52,56,59,63,67,72,76,81,86,92,98,104,111,118,125,133,142,151,161,171,182,194,206,219,233,248,264,281,299,318,338,360,383,407,433,461,490,521,554,589,627,666,708,753,800,851,904,960,1020,1084,1152,1223,1299,1379,1464,1554,1649,1750,1856,1969,2088,2213,2346,2486,2633,2788,2952,3124,3305,3496,3696,3906,4126,4357,4598,4851,5115,5391,5678,5978,6289,6613,6949,7297,7658,8031,8416,8812,9221,9641,10071,10512,10963,11424,11893,12371,12856,13347,13844,14346,14852,15361,15872,16384,16895,17406,17915,18421,18923,19420,19911,20396,20874,21343,21804,22255,22696,23126,23546,23955,24351,24736,25109,25470,25818,26154,26478,26789,27089,27376,27652,27916,28169,28410,28641,28861,29071,29271,29462,29643,29815,29979,30134,30281,30421,30554,30679,30798,30911,31017,31118,31213,31303,31388,31468,31544,31615,31683,31747,31807,31863,31916,31967,32014,32059,32101,32140,32178,32213,32246,32277,32306,32334,32360,32384,32407,32429,32449,32468,32486,32503,32519,32534,32548,32561,32573,32585,32596,32606,32616,32625,32634,32642,32649,32656,32663,32669,32675,32681,32686,32691,32695,32700,32704,32708,32711,32715,32718,32721,32724,32726,32729,32731,32733,32735,32737,32739,32741,32742,32744,32745,32746,32748,32749,32750,32751,32752,32753,32754,32755,32755,32756};
	return nil;
}

loaded(): int
{
	return blk != nil;
}

u32(o: int): int
{
	return int B[o] | int B[o+1]<<8 | int B[o+2]<<16 | int B[o+3]<<24;
}

vec(n: int): array of real
{
	a := array[n] of real;
	for(i := 0; i < n; i++)
		a[i] = math->bits32real(u32(cur+4*i));
	cur += 4*n;
	return a;
}

lin(rows, n, bias: int): ref Lin
{
	l := ref Lin(cur, rows, n, nil, nil, array[rows] of int);
	for(r := 0; r < rows; r++){
		s := 0;
		o := cur + r*n;
		for(i := 0; i < n; i++){
			v := int B[o+i];
			if(v >= 128)
				v -= 256;
			s += v;
			B[o+i] ^= byte 16r80;
		}
		l.sum[r] = s;
	}
	cur += (rows*n + 3) & ~3;
	l.s = vec(rows);
	if(bias)
		l.b = vec(rows);
	return l;
}

# the blob's layout, in the order of tools/pawn_blob.py
loadweights(file: string): string
{
	fd := sys->open(file, Sys->OREAD);
	if(fd == nil)
		return sys->sprint("cannot open %s: %r", file);
	(ok, dir) := sys->fstat(fd);
	if(ok < 0)
		return sys->sprint("%s: %r", file);
	b := array[int dir.length] of byte;
	for(n := 0; n < len b; ){
		r := sys->read(fd, b[n:], len b - n);
		if(r <= 0)
			return sys->sprint("reading %s: %r", file);
		n += r;
	}
	B = b;
	if(len B < 64 || u32(0) != MAGIC || u32(4) != D || u32(8) != L || u32(12) != H ||
	   u32(16) != HID || u32(20) != NF || u32(60) != len B){
		B = nil;
		return file+": not a TinyPawn david.bin";
	}
	cur = 64;
	gsc = vec(4);
	piece = vec(NPIECE*D);
	square = vec(64*D);
	castlee = vec(NCASTLE*D);
	epe = vec(NEP*D);
	tmpl = lin(NREL, GT, 1);
	bl := array[L] of ref Blk;
	for(l := 0; l < L; l++){
		k := ref Blk;
		k.sc = vec(16);
		k.n1 = vec(D);
		k.qkv = lin(3*D, D, 0);
		k.qn = vec(HD);
		k.kn = vec(HD);
		k.gc = lin(GH, 64*GP, 1);
		k.gn1w = vec(GH);
		k.gn1b = vec(GH);
		k.gm = lin(H*GZ, GH, 1);
		k.gn2w = vec(GZ);
		k.gn2b = vec(GZ);
		k.proj = lin(D, D, 0);
		k.n2 = vec(D);
		k.up = lin(2*HID, D, 0);
		k.down = lin(D, HID, 0);
		bl[l] = k;
	}
	norm = vec(D);
	pql = lin(PD, D, 1);
	pkl = lin(PD, D, 1);
	v1 = lin(VD, D, 1);
	v2 = lin(64, 64*VD, 1);
	v3 = lin(1, 64, 1);
	if(cur != len B){
		B = nil;
		return file+": wrong size";
	}

	x = array[64*D] of int;
	ex = array[64] of int;
	Y = array[64*D] of byte;
	ysum = array[64] of int;
	yr = array[64] of Rq;
	nq = array[D] of int;
	qb = array[64*D] of byte;
	kb = array[64*D] of byte;
	ao = array[64*D] of byte;
	qsum = array[64*H] of int;
	ksum = array[64*H] of int;
	vt = array[D*64] of byte;
	asum = array[64] of int;
	hb = array[64*HID] of byte;
	hsum = array[64] of int;
	mm = array[64*2*HID] of int;
	tq = array[H*(NREL+1)] of int;
	fx = array[H*(NF+1)] of int;
	code = array[64] of int;
	rj = array[64] of int;
	for(j := 0; j < 64; j++)
		rj[j] = (j>>3)*15 + (j&7);
	qkf = array[HD] of real;
	gabz = array[64*GP] of real;
	gabg = array[GH] of real;
	cs = array[H] of real;
	gabc = array[GZ] of real;
	emb = array[D] of real;
	embnw = array[D] of real;
	fp = array[PD] of real;
	vf = array[64*VD] of real;
	h2 = array[64] of real;
	coef = array[H*GT] of int;
	sc8 = array[64] of int;
	pq = array[64] of int;
	rv = array[HD] of Rq;
	rp = array[D] of Rq;
	rg = array[HID] of Rq;
	ru = array[HID] of Rq;
	pqk = array[] of {array[64*PD] of int, array[64*PD] of int};
	pqks = array[] of {array[64] of real, array[64] of real};
	blk = bl;
	return nil;
}

# ---------------------------------------------------------------- integer helpers

sat8(v: int): int
{
	if(v > 127)
		return 127;
	if(v < -127)
		return -127;
	return v;
}

sat16(v: int): int
{
	if(v > 32767)
		return 32767;
	if(v < -32767)
		return -32767;
	return v;
}

# round half away from zero, as (int)(v ± 0.5) in C: Limbo's real to int
q8(v: real): int
{
	return sat8(int v);
}

q16(v: real): int
{
	if(v > 65535.0)
		return 32767;
	if(v < -65535.0)
		return -32767;
	return sat16(int v);
}

# y ~= x*f for |x| < 2^xbits, m in [2^14, 2^15)
mkrq(f: real, xbits: int): Rq
{
	if(!(f > 0.0))
		return Rq(0, 0, 0);
	e := math->ilogb(f) + 1;	# f = fr * 2^e, fr in [0.5, 1)
	m := int (math->scalbn(f, -e) * 32768.0);
	if(m == 32768){
		m = 16384;
		e++;
	}
	pre := 0;
	if(xbits > 16)
		pre = xbits-16;
	return Rq(m, pre, 15-e-pre);
}

rqa(x: int, r: Rq): int
{
	if(r.pre)
		x = (x + (1<<(r.pre-1))) >> r.pre;
	v := x*r.m;
	if(r.post > 0)
		return (v + (1<<(r.post-1))) >> r.post;
	return v << -r.post;
}

# rqa then the square's exponent, in one step (the intermediate value
# would overflow)
rqares(x: int, r: Rq, e: int): int
{
	if(r.pre)
		x = (x + (1<<(r.pre-1))) >> r.pre;
	v := x*r.m;
	s := r.post + e;
	if(s > 0){
		if(s > 30)
			return 0;
		return (v + (1<<(s-1))) >> s;
	}
	w := big v << -s;
	if(w > big 65535)
		return 65535;
	if(w < big -65535)
		return -65535;
	return int w;
}

rqa64(x: big, r: Rq): int
{
	v := x * big r.m;
	if(r.post > 0)
		v = (v + (big 1 << (r.post-1))) >> r.post;
	else
		v <<= -r.post;
	if(v > big 2147483647)
		return 2147483647;
	if(v < big -2147483647)
		return -2147483647;
	return int v;
}

expq15(x: int): int
{
	if(x > 4095)
		return 0;
	return (EXH[x>>6] * EXL[x&63]) >> 15;
}

siluq8(g: int): int
{
	k := g>>4;
	sg: int;
	if(k >= 128)
		sg = 32767;
	else if(k < -128)
		sg = 0;
	else{
		a := SIG[k+128];
		sg = a + (((SIG[k+129]-a) * (g&15)) >> 4);
	}
	return (g * (sg>>3)) >> 12;
}

# the C engine's exp and erf: only + - * /, floor and ldexp, so that
# every target computes the same values
detexp(v: real): real
{
	if(v < -87.0)
		v = -87.0;
	if(v > 88.0)
		v = 88.0;
	n := math->floor(v*1.44269504 + 0.5);
	r := (v - n*0.693145751953125) - n*1.428606765330187e-06;
	p := 1.0 + r*(1.0 + r*(0.5 + r*(1.0/6.0 + r*(1.0/24.0 + r*(1.0/120.0 + r*(1.0/720.0 + r*(1.0/5040.0)))))));
	return math->scalbn(p, int n);
}

deterf(v: real): real
{
	z := math->fabs(v);
	t := 1.0/(1.0 + 0.5*z);
	c := t*detexp(-z*z - 1.26551223 +
		t*(1.00002368 + t*(0.37409196 + t*(0.09678418 + t*(-0.18628806 +
		t*(0.27886807 + t*(-1.13520398 + t*(1.48851587 + t*(-0.82215223 + t*0.17087277)))))))));
	if(v >= 0.0)
		return 1.0-c;
	return c-1.0;
}

gelu(v: real): real
{
	return 0.5*v*(1.0 + deterf(v*0.70710678));
}

layernorm(z: array of real, n: int, w, b: array of real)
{
	m := 0.0;
	for(i := 0; i < n; i++)
		m += z[i];
	m /= real n;
	v := 0.0;
	for(i = 0; i < n; i++){
		d := z[i]-m;
		v += d*d;
	}
	r := 1.0/math->sqrt(v/real n + EPS);
	for(i = 0; i < n; i++)
		z[i] = (z[i]-m)*r*w[i] + b[i];
}

# Dot products of the rows of a weight tile with 64 activation rows,
# both shifted bytes: out[t*l.rows + i] = sum_j w[i][j]*y[t][j], signed.
# Nine tenths of a pass: in C when the kernel has $Qmat; else here, two
# weight rows by two activation rows at a time, unsigned with the sums
# correcting for the shift.
matmul(l: ref Lin, y: array of byte, ysum: array of int, out: array of int)
{
	if(qmat != nil){
		qmat->mul(B, l.w, l.rows, l.n, y, 64, out);
		return;
	}
	n := l.n;
	rows := l.rows;
	c := 16384*n;
	ws := l.sum;
	for(t := 0; t < 64; t += 2){
		y0 := t*n;
		y1 := y0+n;
		o0 := t*rows;
		o1 := o0+rows;
		sy0 := ysum[t];
		sy1 := ysum[t+1];
		w0 := l.w;
		for(i := 0; i < rows; i += 2){
			w1 := w0+n;
			s00 := 0;
			s01 := 0;
			s10 := 0;
			s11 := 0;
			for(j := 0; j < n; j++){
				a := int B[w0+j];
				b := int B[w1+j];
				u := int y[y0+j];
				v := int y[y1+j];
				s00 += a*u;
				s01 += a*v;
				s10 += b*u;
				s11 += b*v;
			}
			out[o0+i] = s00 - 128*(ws[i]+sy0) - c;
			out[o1+i] = s01 - 128*(ws[i]+sy1) - c;
			out[o0+i+1] = s10 - 128*(ws[i+1]+sy0) - c;
			out[o1+i+1] = s11 - 128*(ws[i+1]+sy1) - c;
			w0 = w1+n;
		}
	}
}

# a weight row as signed bytes
w8(l: ref Lin, r, i: int): int
{
	return int B[l.w + r*l.n + i] - 128;
}

# ---------------------------------------------------------------- norms and residual

rmsprep(w: array of real, sout: real)
{
	mx := 1e-30;
	for(d := 0; d < D; d++)
		mx = math->fmax(mx, math->fabs(w[d]));
	for(d = 0; d < D; d++)
		nq[d] = int (w[d]/mx*32767.0);
	nmul = mx/sout/32767.0;
}

rmsrq(t: int): Rq
{
	ss := 0.0;
	o := t*D;
	for(d := 0; d < D; d++){
		v := x[o+d];
		ss += real (v*v);
	}
	if(ss == 0.0)
		return Rq(0, 0, 0);
	return mkrq(nmul/math->sqrt(ss/real D), 30);
}

# y = the norm of every row, shifted bytes, and its sums
rmsall(save: int)
{
	for(t := 0; t < 64; t++){
		q := rmsrq(t);
		if(save)
			yr[t] = q;
		o := t*D;
		s := 0;
		for(d := 0; d < D; d++){
			v := sat8(rqa(x[o+d]*nq[d], q));
			s += v;
			Y[o+d] = byte (v+128);
		}
		ysum[t] = s;
	}
}

reshi(growth: real): int
{
	g := growth*1.5;
	hi := 21844;
	if(g > 1.0)
		hi = int math->floor(32767.0/g);
	if(hi < 1)
		hi = 1;
	return hi;
}

# the max of each square brought under hi before an addition
renorm(hi: int)
{
	lo := hi/4;
	for(t := 0; t < 64; t++){
		o := t*D;
		m := 0;
		for(d := 0; d < D; d++){
			a := x[o+d];
			if(a < 0)
				a = -a;
			if(a > m)
				m = a;
		}
		sh := 0;
		while((m>>sh) > hi)
			sh++;
		if(sh){
			r := 1<<(sh-1);
			for(d = 0; d < D; d++)
				x[o+d] = (x[o+d] + r) >> sh;
			ex[t] += sh;
		}else
			while(m && m < lo && ex[t] > -24){
				for(d = 0; d < D; d++)
					x[o+d] *= 2;
				m *= 2;
				ex[t]--;
			}
	}
}

# line of sight from square i: 1 + channel (0 direct orth, 1 direct
# diag, 2 orth through a piece, 3 diag through a piece), 0 otherwise
los(i: int)
{
	for(j := 0; j < 64; j++)
		code[j] = 0;
	r := i>>3;
	f := i&7;
	for(d := 0; d < 8; d++){
		n := 0;
		rr := r;
		ff := f;
		for(;;){
			rr += losdr[d];
			ff += losdf[d];
			if(rr < 0 || rr > 7 || ff < 0 || ff > 7)
				break;
			sq := rr*8+ff;
			code[sq] = 1 + (d >= 4) + 2*n;
			if(board[sq] && ++n > 1)
				break;
		}
	}
}

# ---------------------------------------------------------------- one block

block(k: ref Blk)
{
	sc := k.sc;
	(sy1, sq, sk, sv, sa, sy2, sh) := (sc[0], sc[1], sc[2], sc[3], sc[4], sc[5], sc[6]);

	rmsprep(k.n1, sy1);
	rmsall(1);

	# QKV: v integer; q and k through a float QK-norm
	l := k.qkv;
	matmul(l, Y, ysum, mm);
	for(part := 0; part < 3; part++){
		qkn := k.qn;
		dst := qb;
		dsum := qsum;
		sout := sq;
		if(part == 1)
			(qkn, dst, dsum, sout) = (k.kn, kb, ksum, sk);
		for(h := 0; h < H; h++){
			r0 := part*D + h*HD;
			if(part == 2){
				for(i := 0; i < HD; i++)
					rv[i] = mkrq(l.s[r0+i]*sy1/sv, 21);
				for(t := 0; t < 64; t++)
					for(i = 0; i < HD; i++)
						vt[(h*HD+i)*64 + t] = byte (sat8(rqa(mm[t*3*D + r0+i], rv[i])) + 128);
				continue;
			}
			for(t := 0; t < 64; t++){
				ss := 0.0;
				o := t*3*D + r0;
				for(i := 0; i < HD; i++){
					qkf[i] = real mm[o+i] * (l.s[r0+i]*sy1);
					ss += qkf[i]*qkf[i];
				}
				r := 1.0/math->sqrt(ss/real HD + EPS_RMS);
				s := 0;
				o = t*D + h*HD;
				for(i = 0; i < HD; i++){
					v := q8(qkf[i]*r*(qkn[i]/sout));
					s += v;
					dst[o+i] = byte (v+128);
				}
				dsum[t*H+h] = s;
			}
		}
	}

	# GAB: group means -> compress -> gelu -> LN -> mix -> gelu -> LN per head
	cw := D/GP;
	for(t := 0; t < 64; t++)
		for(p := 0; p < GP; p++){
			s := 0;
			o := t*D + p*cw;
			for(i := 0; i < cw; i++)
				s += int Y[o+i] - 128;
			gabz[t*GP+p] = real s * sy1 / real cw;
		}
	l = k.gc;
	for(o := 0; o < GH; o++){
		s := 0.0;
		w := l.w + o*l.n;
		for(i := 0; i < 64*GP; i++)
			s += real (int B[w+i] - 128) * gabz[i];
		gabg[o] = gelu(s*l.s[o] + l.b[o]);
	}
	layernorm(gabg, GH, k.gn1w, k.gn1b);
	l = k.gm;
	for(h := 0; h < H; h++){
		for(j := 0; j < GZ; j++){
			o = h*GZ + j;
			s := 0.0;
			for(i := 0; i < GH; i++)
				s += real w8(l, o, i) * gabg[i];
			gabc[j] = gelu(s*l.s[o] + l.b[o]);
		}
		layernorm(gabc, GZ, k.gn2w, k.gn2b);
		mx := 1e-12;
		for(i := 0; i < GT; i++)
			mx = math->fmax(mx, math->fabs(gabc[i]));
		cs[h] = mx/127.0;
		for(i = 0; i < GT; i++)
			coef[h*GT+i] = q8(gabc[i]/cs[h]);
		fx[h*(NF+1)] = 0;
		for(i = 0; i < NF; i++)
			fx[h*(NF+1)+1+i] = q16(gabc[GT+i]*256.0);
	}
	# the block's relative templates: tq[h][r] = coef[h].Wt[r] + bt[r], Q8
	l = tmpl;
	for(r := 0; r < NREL; r++){
		w := l.w + r*GT;
		for(h = 0; h < H; h++){
			s := 0;
			for(i := 0; i < GT; i++)
				s += (int B[w+i] - 128) * coef[h*GT+i];
			tq[h*(NREL+1)+r] = q16((real s*l.s[r]*cs[h] + l.b[r]) * 256.0);
		}
	}

	# integer attention: Q8 scores, table exp, integer normalization
	rqk := mkrq(sq*sk/math->sqrt(real HD)*256.0, 19);
	ro := mkrq(sv/32767.0/sa, 22);
	cq := 16384*HD;
	for(i := 0; i < 64; i++){
		los(i);
		bi := rj[i] + 7*15 + 7;
		as := 0;
		for(h = 0; h < H; h++){
			qo := i*D + h*HD;
			qs := qsum[i*H+h];
			tb := h*(NREL+1) + bi;
			fo := h*(NF+1);
			mx := -16r7fffffff;
			for(j := 0; j < 64; j++){
				ko := j*D + h*HD;
				s := 0;
				for(d := 0; d < HD; d++)
					s += int qb[qo+d] * int kb[ko+d];
				v := rqa(s - 128*(qs+ksum[j*H+h]) - cq, rqk) + tq[tb-rj[j]] + fx[fo+code[j]];
				sc8[j] = v;
				if(v > mx)
					mx = v;
			}
			sum := 0;
			for(j = 0; j < 64; j++){
				pq[j] = expq15(mx-sc8[j]);
				sum += pq[j];
			}
			R := 2147418112/sum;		# 32767*65536/sum
			ps := 0;
			for(j = 0; j < 64; j++){
				pq[j] = (pq[j]*R + 32768) >> 16;
				ps += pq[j];
			}
			for(d := 0; d < HD; d++){
				vo := (h*HD+d)*64;
				s := 0;
				for(j = 0; j < 64; j++)
					s += pq[j] * int vt[vo+j];
				v := sat8(rqa(s - 128*ps, ro));
				as += v;
				ao[qo+d] = byte (v+128);
			}
		}
		asum[i] = as;
	}

	# projection, added to the residual
	renorm(reshi(sc[7]));
	l = k.proj;
	matmul(l, ao, asum, mm);
	for(o = 0; o < D; o++)
		rp[o] = mkrq(l.s[o]*sa/RES_BASE, 21);
	for(t = 0; t < 64; t++){
		e := ex[t];
		for(o = 0; o < D; o++)
			x[t*D+o] = sat16(x[t*D+o] + rqares(mm[t*D+o], rp[o], e));
	}

	# SwiGLU MLP
	renorm(reshi(sc[8]));
	rmsprep(k.n2, sy2);
	rmsall(0);
	l = k.up;
	matmul(l, Y, ysum, mm);
	for(j := 0; j < HID; j++){
		rg[j] = mkrq(l.s[j]*sy2*256.0, 21);
		ru[j] = mkrq(l.s[HID+j]*sy2*256.0, 21);
	}
	rh := mkrq(1.0/(sh*65536.0), 0);	# silu(g)*u is Q16
	for(t = 0; t < 64; t++){
		o = t*2*HID;
		s := 0;
		for(j = 0; j < HID; j++){
			gg := rqa(mm[o+j], rg[j]);
			u := rqa(mm[o+HID+j], ru[j]);
			v := sat8(rqa64(big siluq8(gg) * big u, rh));
			s += v;
			hb[t*HID+j] = byte (v+128);
		}
		hsum[t] = s;
	}
	l = k.down;
	matmul(l, hb, hsum, mm);
	for(o = 0; o < D; o++)
		rp[o] = mkrq(l.s[o]*sh/RES_BASE, 22);
	for(t = 0; t < 64; t++){
		e := ex[t];
		for(o = 0; o < D; o++)
			x[t*D+o] = sat16(x[t*D+o] + rqares(mm[t*D+o], rp[o], e));
	}
}

# ---------------------------------------------------------------- the pass

forward(b: array of int, castle, ep: int, idx: array of int): (array of real, real)
{
	if(blk == nil)
		return (nil, 0.0);
	sfin := gsc[1];
	board = b;

	# embeddings: piece + square + castling + en passant
	for(d := 0; d < D; d++)
		embnw[d] = castlee[castle*D+d] + epe[ep*D+d];
	for(t := 0; t < 64; t++){
		m := 0.0;
		for(d = 0; d < D; d++){
			emb[d] = piece[b[t]*D+d] + square[t*D+d] + embnw[d];
			m = math->fmax(m, math->fabs(emb[d]));
		}
		xe := 0;
		while(m / math->scalbn(RES_BASE, xe) > 4096.0)
			xe++;
		while(m > 0.0 && m / math->scalbn(RES_BASE, xe) < 1024.0 && xe > -24)
			xe--;
		ex[t] = xe;
		u := math->scalbn(RES_BASE, xe);
		for(d = 0; d < D; d++)
			x[t*D+d] = q16(emb[d]/u);
	}
	# no pawn_yield() as in the C engine: the VM preempts a pass by
	# itself (2048 instructions, or 2048 backward jumps when compiled)
	for(l := 0; l < L; l++)
		block(blk[l]);

	# final norm, then the policy: pq and pk for the 64 squares,
	# quantized per square; logits only for the moves asked
	rmsprep(norm, sfin);
	rmsall(0);
	for(part := 0; part < 2; part++){
		ln := pql;
		if(part)
			ln = pkl;
		matmul(ln, Y, ysum, mm);
		dst := pqk[part];
		ds := pqks[part];
		for(t = 0; t < 64; t++){
			mx := 1e-12;
			for(o := 0; o < PD; o++){
				fp[o] = real mm[t*PD+o] * ln.s[o] * sfin + ln.b[o];
				mx = math->fmax(mx, math->fabs(fp[o]));
			}
			ds[t] = mx/127.0;
			for(o = 0; o < PD; o++)
				dst[t*PD+o] = q8(fp[o]/ds[t]);
		}
	}
	ps := 1.0/math->sqrt(real PD);
	lg := array[len idx] of real;
	for(i := 0; i < len idx; i++){
		fr := idx[i]>>6;
		t = idx[i]&63;
		s := 0;
		for(o := 0; o < PD; o++)
			s += pqk[0][fr*PD+o] * pqk[1][t*PD+o];
		lg[i] = real s * pqks[0][fr] * pqks[1][t] * ps;
	}

	# value: v1 per square (gelu) -> v2 (gelu) -> v3
	matmul(v1, Y, ysum, mm);
	for(t = 0; t < 64; t++)
		for(o := 0; o < VD; o++)
			vf[t*VD+o] = gelu(real mm[t*VD+o] * v1.s[o] * sfin + v1.b[o]);
	for(o = 0; o < 64; o++){
		s := 0.0;
		w := v2.w + o*v2.n;
		for(i = 0; i < 64*VD; i++)
			s += real (int B[w+i] - 128) * vf[i];
		h2[o] = gelu(s*v2.s[o] + v2.b[o]);
	}
	s := 0.0;
	for(i = 0; i < 64; i++)
		s += real w8(v3, 0, i) * h2[i];
	return (lg, s*v3.s[0] + v3.b[0]);
}

think(p: ref Pos, hist: array of int): (int, int, string)
{
	(b, c, e, idx, mv) := encode(p);
	if(len mv == 0)
		return (-1, 0, nil);		# mate or stalemate
	if(len mv == 1)
		return (mv[0], -1, nil);	# forced
	if(blk == nil)
		return (-1, 0, "no weights loaded");
	(lg, v) := forward(b, c, e, idx);
	pw := 1.0/(1.0 + math->exp(-v));
	best := -1;
	for(pass := 0; pass < 2 && best < 0; pass++)
		for(i := 0; i < len mv; i++){
			if(best >= 0 && lg[i] <= lg[best])
				continue;
			if(pass == 0 && pw > 0.6){
				q := p.copy();
				q.make(mv[i]);
				hq := q.hash() & 16rFFFF;
				seen := 0;
				for(j := 0; j < len hist; j++)
					if(hist[j] == hq)
						seen = 1;
				if(seen)
					continue;
			}
			best = i;
		}
	return (mv[best], int (1000.0*pw), nil);
}
