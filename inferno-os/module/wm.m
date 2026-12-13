Wm: module
{
	# Nao ha PATH aqui de proposito: o wm.b declara a interface inline
	# (Wm: module { init: fn(...) }) e o modulo mora em /dis/wm/wm.dis,
	# que e' o caminho que o proprio wm usa em command().
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};
