#include "limbo.h"

/*
 * The canonical form of a real in a .dis is two 32-bit words, the high
 * one first.  The halves are taken through unsigned int: on a 64-bit
 * host ulong is 64 bits wide, ul[0] was the whole double and ul[1] past
 * its end, so every real constant came out with its words in the wrong
 * order (1.5 loaded as 2.1e-314).
 */
void
dtocanon(double f, ulong v[])
{
	union { double d; unsigned int ui[2]; } a;

	a.d = 1.;
	if(a.ui[0]){
		a.d = f;
		v[0] = a.ui[0];
		v[1] = a.ui[1];
	}else{
		a.d = f;
		v[0] = a.ui[1];
		v[1] = a.ui[0];
	}
}

double
canontod(ulong v[2])
{
	union { double d; unsigned int ui[2]; } a;

	a.d = 1.;
	if(a.ui[0]) {
		a.ui[0] = v[0];
		a.ui[1] = v[1];
	}
	else {
		a.ui[1] = v[0];
		a.ui[0] = v[1];
	}
	return a.d;
}
