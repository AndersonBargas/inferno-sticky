/*
 * Synthetic window overflow/underflow test (round 69).
 *
 * THIS FILE IS COMPILED WITH THE WINDOWED ABI on purpose (its own rule in
 * the Makefile, -mabi=windowed): each recursive call becomes `entry` +
 * `call8` and the LX7 window file has 64 registers = 8 nested call8.
 * With 24 levels the ninth call8 needs WindowOverflow8, and the whole
 * return path goes through WindowUnderflow8 -- the two trap.S handlers.
 *
 * Each level checks, after the child returns, that its four locals (which
 * the compiler puts in callee-saved registers, hence in the window) are
 * still intact, and that the child returned exactly the value that was
 * passed.  Any window corruption becomes -1/-2 instead of silence.
 *
 * It calls no call0 function and touches no global data: only integer
 * arithmetic, so it can run with the window rotated without depending on
 * the rest of the kernel.
 */

int
wtest(int n, int seed)
{
	int a, b, c, d, x, r;

	a = seed + n;
	b = seed ^ (n * 0x01010101);
	c = n * 7 + 3;
	d = (seed >> 3) + n;
	x = (a + b) ^ (c + d);
	if(n <= 0)
		return seed;
	r = wtest(n - 1, x);
	if(((a + b) ^ (c + d)) != x)
		return -1;		/* locals corrupted in the call8 */
	if(r != x)
		return -2;		/* the child did not return the argument */
	return seed;
}
