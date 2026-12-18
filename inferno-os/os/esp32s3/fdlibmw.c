/*
 * The standard names over fdlibm's __ieee754_* kernels.  On emu these
 * come from the host libc; here they replace libkern's short versions
 * (sqrt by frexp and Newton, exp/log/pow by series), which are not
 * correctly rounded.  fdlibm calls sqrt and pow by these names too.
 */
#include "lib9.h"
#include "mathi.h"

double	sqrt(double x){ return __ieee754_sqrt(x); }
double	pow(double x, double y){ return __ieee754_pow(x, y); }
double	exp(double x){ return __ieee754_exp(x); }
double	log(double x){ return __ieee754_log(x); }
double	log10(double x){ return __ieee754_log10(x); }
double	fmod(double x, double y){ return __ieee754_fmod(x, y); }
