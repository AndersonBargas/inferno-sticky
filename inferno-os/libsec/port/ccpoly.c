#include "os.h"
#include <libsec.h>

/*
 * ChaCha20-Poly1305 (RFC 8439), the AEAD of TLS 1.3 for machines without
 * AES instructions.  Add, xor, rotate and 32x32->64 multiply only: no
 * tables, and the time taken depends on the lengths alone.
 */

#define ROT(x, n)	((x)<<(n) | (x)>>(32-(n)))
#define QR(a, b, c, d) \
	a += b; d ^= a; d = ROT(d, 16); \
	c += d; b ^= c; b = ROT(b, 12); \
	a += b; d ^= a; d = ROT(d, 8); \
	c += d; b ^= c; b = ROT(b, 7)

enum {
	M26 = 0x3ffffff,
};

typedef struct Poly Poly;
struct Poly
{
	u32int	r[5];		/* the key, clamped, 26 bits a word */
	u32int	h[5];		/* the sum so far */
	u32int	pad[4];
};

static u32int
le32(const uchar *p)
{
	return p[0] | p[1]<<8 | p[2]<<16 | (u32int)p[3]<<24;
}

static void
put32(uchar *p, u32int v)
{
	p[0] = v;
	p[1] = v>>8;
	p[2] = v>>16;
	p[3] = v>>24;
}

/* words of p can be read as they lie: aligned, on a little-endian machine */
static int
wordable(const uchar *p)
{
	union { u32int w; uchar b[4]; } u;

	u.w = 1;
	return u.b[0] == 1 && ((ulong)p & 3) == 0;
}

static void
setupchacha(u32int s[16], const uchar key[32], const uchar nonce[12], u32int ctr)
{
	int i;

	s[0] = 0x61707865;
	s[1] = 0x3320646e;
	s[2] = 0x79622d32;
	s[3] = 0x6b206574;
	for(i = 0; i < 8; i++)
		s[4+i] = le32(key + 4*i);
	s[12] = ctr;
	for(i = 0; i < 3; i++)
		s[13+i] = le32(nonce + 4*i);
}

/* one block of key stream, as words; the counter moves on */
static void
block(u32int s[16], u32int o[16])
{
	u32int x0, x1, x2, x3, x4, x5, x6, x7, x8, x9, xa, xb, xc, xd, xe, xf;
	int i;

	x0 = s[0]; x1 = s[1]; x2 = s[2]; x3 = s[3];
	x4 = s[4]; x5 = s[5]; x6 = s[6]; x7 = s[7];
	x8 = s[8]; x9 = s[9]; xa = s[10]; xb = s[11];
	xc = s[12]; xd = s[13]; xe = s[14]; xf = s[15];
	for(i = 0; i < 10; i++){
		QR(x0, x4, x8, xc);
		QR(x1, x5, x9, xd);
		QR(x2, x6, xa, xe);
		QR(x3, x7, xb, xf);
		QR(x0, x5, xa, xf);
		QR(x1, x6, xb, xc);
		QR(x2, x7, x8, xd);
		QR(x3, x4, x9, xe);
	}
	o[0] = x0 + s[0]; o[1] = x1 + s[1]; o[2] = x2 + s[2]; o[3] = x3 + s[3];
	o[4] = x4 + s[4]; o[5] = x5 + s[5]; o[6] = x6 + s[6]; o[7] = x7 + s[7];
	o[8] = x8 + s[8]; o[9] = x9 + s[9]; o[10] = xa + s[10]; o[11] = xb + s[11];
	o[12] = xc + s[12]; o[13] = xd + s[13]; o[14] = xe + s[14]; o[15] = xf + s[15];
	s[12]++;
}

static void
chacha(u32int s[16], uchar *p, ulong n)
{
	u32int o[16], *w;
	uchar b[4];
	ulong i;

	if(wordable(p))
		for(; n >= 64; n -= 64, p += 64){
			block(s, o);
			w = (u32int*)p;
			for(i = 0; i < 16; i += 4){
				w[i] ^= o[i];
				w[i+1] ^= o[i+1];
				w[i+2] ^= o[i+2];
				w[i+3] ^= o[i+3];
			}
		}
	while(n > 0){
		block(s, o);
		for(i = 0; i < 64 && n > 0; i++, n--){
			if((i & 3) == 0)
				put32(b, o[i>>2]);
			*p++ ^= b[i&3];
		}
	}
	secureZero(o, sizeof(o));
	secureZero(b, sizeof(b));
}

static void
polyinit(Poly *P, const uchar key[32])
{
	u32int a, b, c, d;
	int i;

	a = le32(key) & 0x0fffffff;
	b = le32(key+4) & 0x0ffffffc;
	c = le32(key+8) & 0x0ffffffc;
	d = le32(key+12) & 0x0ffffffc;
	P->r[0] = a & M26;
	P->r[1] = (a>>26 | b<<6) & M26;
	P->r[2] = (b>>20 | c<<12) & M26;
	P->r[3] = (c>>14 | d<<18) & M26;
	P->r[4] = d>>8;
	for(i = 0; i < 5; i++)
		P->h[i] = 0;
	for(i = 0; i < 4; i++)
		P->pad[i] = le32(key + 16 + 4*i);
}

/* h = (h + block + 2^128) * r mod 2^130-5, for each whole block */
static void
polyblocks(Poly *P, const uchar *p, ulong n)
{
	u32int r0, r1, r2, r3, r4, s1, s2, s3, s4, h0, h1, h2, h3, h4;
	u32int a, b, c, d;
	u64int d0, d1, d2, d3, d4;
	int words;

	r0 = P->r[0]; r1 = P->r[1]; r2 = P->r[2]; r3 = P->r[3]; r4 = P->r[4];
	s1 = r1*5; s2 = r2*5; s3 = r3*5; s4 = r4*5;
	h0 = P->h[0]; h1 = P->h[1]; h2 = P->h[2]; h3 = P->h[3]; h4 = P->h[4];
	words = wordable(p);
	for(; n >= 16; n -= 16, p += 16){
		if(words){
			a = ((u32int*)p)[0];
			b = ((u32int*)p)[1];
			c = ((u32int*)p)[2];
			d = ((u32int*)p)[3];
		}else{
			a = le32(p);
			b = le32(p+4);
			c = le32(p+8);
			d = le32(p+12);
		}
		h0 += a & M26;
		h1 += (a>>26 | b<<6) & M26;
		h2 += (b>>20 | c<<12) & M26;
		h3 += (c>>14 | d<<18) & M26;
		h4 += d>>8 | 1<<24;

#define MUL(x, y)	((u64int)(x)*(y))
		d0 = MUL(h0, r0) + MUL(h1, s4) + MUL(h2, s3) + MUL(h3, s2) + MUL(h4, s1);
		d1 = MUL(h0, r1) + MUL(h1, r0) + MUL(h2, s4) + MUL(h3, s3) + MUL(h4, s2);
		d2 = MUL(h0, r2) + MUL(h1, r1) + MUL(h2, r0) + MUL(h3, s4) + MUL(h4, s3);
		d3 = MUL(h0, r3) + MUL(h1, r2) + MUL(h2, r1) + MUL(h3, r0) + MUL(h4, s4);
		d4 = MUL(h0, r4) + MUL(h1, r3) + MUL(h2, r2) + MUL(h3, r1) + MUL(h4, r0);

/* v>>26 in 32 bits, without a 64-bit shift (a call on the Xtensa) */
#define HI26(v)	((u32int)((v)>>32)<<6 | (u32int)(v)>>26)
		c = HI26(d0); h0 = (u32int)d0 & M26; d1 += c;
		c = HI26(d1); h1 = (u32int)d1 & M26; d2 += c;
		c = HI26(d2); h2 = (u32int)d2 & M26; d3 += c;
		c = HI26(d3); h3 = (u32int)d3 & M26; d4 += c;
		c = HI26(d4); h4 = (u32int)d4 & M26;
		h0 += c*5;
		c = h0>>26; h0 &= M26; h1 += c;
	}
	P->h[0] = h0; P->h[1] = h1; P->h[2] = h2; P->h[3] = h3; P->h[4] = h4;
}

/* the AEAD pads each part with zeros to a whole block */
static void
polypadded(Poly *P, const uchar *p, ulong n)
{
	uchar b[16];
	ulong w;

	w = n & ~(ulong)15;
	polyblocks(P, p, w);
	if(n > w){
		memset(b, 0, sizeof(b));
		memmove(b, p + w, n - w);
		polyblocks(P, b, 16);
		secureZero(b, sizeof(b));
	}
}

static void
polytag(Poly *P, uchar tag[16])
{
	u32int h0, h1, h2, h3, h4, g0, g1, g2, g3, g4, c, m;
	u64int f;

	h0 = P->h[0]; h1 = P->h[1]; h2 = P->h[2]; h3 = P->h[3]; h4 = P->h[4];
	c = h1>>26; h1 &= M26; h2 += c;
	c = h2>>26; h2 &= M26; h3 += c;
	c = h3>>26; h3 &= M26; h4 += c;
	c = h4>>26; h4 &= M26; h0 += c*5;
	c = h0>>26; h0 &= M26; h1 += c;

	/* g = h - (2^130-5); take it if that did not borrow */
	g0 = h0 + 5; c = g0>>26; g0 &= M26;
	g1 = h1 + c; c = g1>>26; g1 &= M26;
	g2 = h2 + c; c = g2>>26; g2 &= M26;
	g3 = h3 + c; c = g3>>26; g3 &= M26;
	g4 = h4 + c - (1<<26);
	m = (g4>>31) - 1;
	h0 = (h0 & ~m) | (g0 & m);
	h1 = (h1 & ~m) | (g1 & m);
	h2 = (h2 & ~m) | (g2 & m);
	h3 = (h3 & ~m) | (g3 & m);
	h4 = (h4 & ~m) | (g4 & m);

	f = (u64int)(h0 | h1<<26) + P->pad[0];
	put32(tag, f);
	f = (u64int)(h1>>6 | h2<<20) + P->pad[1] + (u32int)(f>>32);
	put32(tag+4, f);
	f = (u64int)(h2>>12 | h3<<14) + P->pad[2] + (u32int)(f>>32);
	put32(tag+8, f);
	f = (u64int)(h3>>18 | h4<<8) + P->pad[3] + (u32int)(f>>32);
	put32(tag+12, f);
}

/* s is left at block 1, where the text starts */
static void
ccpolytag(u32int s[16], uchar *dat, ulong ndat, uchar *aad, ulong naad, uchar tag[16])
{
	Poly P;
	u32int o[16];
	uchar k[32], len[16];
	int i;

	block(s, o);
	for(i = 0; i < 8; i++)
		put32(k + 4*i, o[i]);
	polyinit(&P, k);
	polypadded(&P, aad, naad);
	polypadded(&P, dat, ndat);
	put32(len, naad);
	put32(len+4, (u64int)naad>>32);
	put32(len+8, ndat);
	put32(len+12, (u64int)ndat>>32);
	polyblocks(&P, len, 16);
	polytag(&P, tag);
	secureZero(&P, sizeof(P));
	secureZero(o, sizeof(o));
	secureZero(k, sizeof(k));
}

/* dat is enciphered in place; tag gets the 16 bytes that authenticate it and aad */
void
ccpoly_encrypt(uchar *dat, ulong ndat, uchar *aad, ulong naad, uchar tag[16], uchar key[32], uchar nonce[12])
{
	u32int s[16];

	setupchacha(s, key, nonce, 1);
	chacha(s, dat, ndat);
	s[12] = 0;
	ccpolytag(s, dat, ndat, aad, naad, tag);
	secureZero(s, sizeof(s));
}

/* -1, and dat as it was, if the tag is not that of dat and aad */
int
ccpoly_decrypt(uchar *dat, ulong ndat, uchar *aad, ulong naad, uchar tag[16], uchar key[32], uchar nonce[12])
{
	u32int s[16];
	uchar t[16];
	int i, diff;

	setupchacha(s, key, nonce, 0);
	ccpolytag(s, dat, ndat, aad, naad, t);
	diff = 0;
	for(i = 0; i < 16; i++)
		diff |= t[i] ^ tag[i];
	secureZero(t, sizeof(t));
	if(diff == 0)
		chacha(s, dat, ndat);
	secureZero(s, sizeof(s));
	return diff == 0 ? 0 : -1;
}
