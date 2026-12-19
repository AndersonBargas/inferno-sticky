#
# Int8 matrix products in C, for small neural nets in Limbo
# (libinterp/qmat.c; wm/chess's engine, appl/sticky/chess/tinypawn.b).
#
# The bytes are "shifted": byte b holds the signed value int b - 128
# (b ^ 16r80 read as int8), so arrays of byte carry int8 without a sign.
#
Qmat: module
{
	PATH:	con "$Qmat";

	# out[t*rows + i] = sum over j < n of w[wo + i*n + j] * y[t*n + j],
	# for i < rows and t < ntok, as signed int8 values (exact, in 32 bits)
	mul:	fn(w: array of byte, wo, rows, n: int, y: array of byte, ntok: int, out: array of int);
};
