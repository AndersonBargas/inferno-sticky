#
# TinyPawn: a searchless chess engine (a small transformer looks at the
# board once and scores every legal move), ported to Limbo from
# https://github.com/Xtardy/tinypawn (MIT, Copyright (c) 2026 Xavier
# Tardy; model architecture and training derived from Deven Joshi's
# pawn, https://github.com/d3xvn/pawn, MIT).  See NOTICE in
# appl/sticky/chess.
#
# Squares: a1 = 0 ... h8 = 63.  Pieces: type PAWN..KING, | BLACK for
# black.  A move is from | to<<6 | promo<<12 (promo 0 or KNIGHT..QUEEN).
#
Tinypawn: module
{
	PATH:	con "/dis/lib/tinypawn.dis";

	EMPTY, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING: con iota;
	BLACK:	con 8;
	STARTFEN:	con "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

	Pos: adt {
		sq:	array of int;	# 64 squares
		stm:	int;		# 0 white, 1 black to move
		castle:	int;		# 1 K, 2 Q, 4 k, 8 q
		ep:	int;		# en passant target square or -1
		half:	int;		# 50-move counter
		full:	int;		# move number

		start:	fn(): ref Pos;
		fen:	fn(s: string): ref Pos;		# nil if it does not parse
		tofen:	fn(p: self ref Pos): string;
		copy:	fn(p: self ref Pos): ref Pos;
		legal:	fn(p: self ref Pos): array of int;
		incheck:	fn(p: self ref Pos): int;
		make:	fn(p: self ref Pos, m: int);
		hash:	fn(p: self ref Pos): int;	# FNV-1a, 32 bits
		find:	fn(p: self ref Pos, uci: string): int;	# the legal move, or -1
	};

	mfrom:	fn(m: int): int;
	mto:	fn(m: int): int;
	mpromo:	fn(m: int): int;
	uci:	fn(m: int): string;

	init:	fn(): string;
	loadweights:	fn(file: string): string;		# the weights (david.bin); nil if loaded
	loaded:	fn(): int;

	# The engine's move for p: policy argmax over the legal moves, and when
	# the side to move is winning (estimate > 60%) a move that repeats a
	# position of hist (16-bit hashes since the last irreversible move) is
	# avoided, as the TinyPawn Lichess bots do.  Underpromotions are never
	# chosen.  Returns the move (-1 if there is none), the estimated win
	# probability of the side to move, in per mille, and an error.
	think:	fn(p: ref Pos, hist: array of int): (int, int, string);

	# One forward pass: logits of moves[] (as from*64+to in the network's
	# frame, see encode) and the value logit.
	forward:	fn(board: array of int, castle, ep: int, idx: array of int): (array of real, real);
	encode:	fn(p: ref Pos): (array of int, int, int, array of int, array of int);
};
