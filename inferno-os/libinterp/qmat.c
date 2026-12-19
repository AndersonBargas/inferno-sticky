/*
 * $Qmat: int8 matrix products for small neural nets in Limbo
 * (module/qmat.m).  The engine of wm/chess spends ~90% of a move in
 * these products (~50M multiply-adds); in Dis each one is a handful of
 * bounds-checked instructions, here it is a few machine instructions.
 *
 * The bytes are shifted (b ^ 0x80 is the int8 value), as the Limbo side
 * keeps them.  The result is exact: products of int8 summed in 32 bits.
 */
#include "lib9.h"
#include "interp.h"
#include "isa.h"
#include "runt.h"
#include "raise.h"
#include "qmatmod.h"

void
qmatmodinit(void)
{
	builtinmod("$Qmat", Qmatmodtab, Qmatmodlen);
}

#define	S(b)	((int)(schar)((b) ^ 0x80))

void
Qmat_mul(void *fp)
{
	F_Qmat_mul *f;
	uchar *w, *w0, *w1, *y, *y0, *y1;
	WORD *out, *o0, *o1;
	int rows, n, ntok, i, j, t;
	int a, b, u, v, s00, s01, s10, s11;

	f = fp;
	rows = f->rows;
	n = f->n;
	ntok = f->ntok;
	if(f->w == H || f->y == H || f->out == H)
		error(exNilref);
	if(rows < 0 || n < 0 || ntok < 0 || f->wo < 0 ||
	   (vlong)rows*n > f->w->len - f->wo ||
	   (vlong)ntok*n > f->y->len ||
	   (vlong)ntok*rows > f->out->len)
		error(exBounds);
	w = f->w->data + f->wo;
	y = f->y->data;
	out = (WORD*)f->out->data;

	/* two weight rows by two tokens: each byte loaded feeds two products */
	for(t = 0; t+1 < ntok; t += 2){
		y0 = y + t*n;
		y1 = y0 + n;
		o0 = out + t*rows;
		o1 = o0 + rows;
		for(i = 0; i+1 < rows; i += 2){
			w0 = w + i*n;
			w1 = w0 + n;
			s00 = s01 = s10 = s11 = 0;
			for(j = 0; j < n; j++){
				a = S(w0[j]);
				b = S(w1[j]);
				u = S(y0[j]);
				v = S(y1[j]);
				s00 += a*u;
				s01 += a*v;
				s10 += b*u;
				s11 += b*v;
			}
			o0[i] = s00;
			o1[i] = s01;
			o0[i+1] = s10;
			o1[i+1] = s11;
		}
		for(; i < rows; i++){
			w0 = w + i*n;
			s00 = s01 = 0;
			for(j = 0; j < n; j++){
				a = S(w0[j]);
				s00 += a*S(y0[j]);
				s01 += a*S(y1[j]);
			}
			o0[i] = s00;
			o1[i] = s01;
		}
	}
	for(; t < ntok; t++){
		y0 = y + t*n;
		o0 = out + t*rows;
		for(i = 0; i < rows; i++){
			w0 = w + i*n;
			s00 = 0;
			for(j = 0; j < n; j++)
				s00 += S(w0[j])*S(y0[j]);
			o0[i] = s00;
		}
	}
}
