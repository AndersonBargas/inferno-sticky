/*
 * ChaCha20-Poly1305 on the host: see test-ccpoly.sh.
 * With an argument, reads "key nonce aad text" in hex, a line each (- for
 * an empty one), and writes "ciphertext tag": to compare with another
 * implementation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef unsigned char uchar;
typedef unsigned long ulong;
typedef uint32_t u32int;
typedef uint64_t u64int;

static void
secureZero(void *p, ulong n)
{
	memset(p, 0, n);
}

#include "ccpoly.c"

static int fails;

static void
check(char *name, int ok)
{
	if(!ok){
		printf("test-ccpoly: FAIL %s\n", name);
		fails++;
	}
}

static int
unhex(uchar *o, char *s)
{
	int n;
	unsigned v;

	for(n = 0; sscanf(s, "%2x", &v) == 1; s += 2)
		o[n++] = v;
	return n;
}

/* Poly1305 alone, whole blocks (RFC 8439 A.3) */
static void
poly(char *name, char *key, char *msg, char *want)
{
	Poly P;
	uchar k[32], m[256], t[16], w[16];
	int n;

	unhex(k, key);
	n = unhex(m, msg);
	unhex(w, want);
	polyinit(&P, k);
	polyblocks(&P, m, n);
	polytag(&P, t);
	check(name, memcmp(t, w, 16) == 0);
}

#define Z16	"00000000000000000000000000000000"
#define F16	"ffffffffffffffffffffffffffffffff"

static void
vectors(void)
{
	static char text[] = "Ladies and Gentlemen of the class of '99: "
		"If I could offer you only one tip for the future, sunscreen would be it.";
	uchar key[32], nonce[12], aad[64], ct[256], want[256], tag[16], b[256];
	u32int s[16];
	int i, n, na;

	/* 2.3.2: the block function */
	for(i = 0; i < 32; i++)
		key[i] = i;
	unhex(nonce, "000000090000004a00000000");
	setupchacha(s, key, nonce, 1);
	memset(b, 0, 64);
	chacha(s, b, 64);
	unhex(want, "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
		"d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e");
	check("RFC 8439 2.3.2", memcmp(b, want, 64) == 0);

	/* 2.8.2: the AEAD */
	for(i = 0; i < 32; i++)
		key[i] = 0x80 + i;
	unhex(nonce, "070000004041424344454647");
	na = unhex(aad, "50515253c0c1c2c3c4c5c6c7");
	n = strlen(text);
	memmove(ct, text, n);
	ccpoly_encrypt(ct, n, aad, na, tag, key, nonce);
	unhex(want, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
		"3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
		"92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
		"3ff4def08e4b7a9de576d26586cec64b6116"
		"1ae10b594f09e26a7e902ecbd0600691");
	check("RFC 8439 2.8.2 text", memcmp(ct, want, n) == 0);
	check("RFC 8439 2.8.2 tag", memcmp(tag, want+n, 16) == 0);
	check("RFC 8439 2.8.2 decrypt", ccpoly_decrypt(ct, n, aad, na, tag, key, nonce) == 0 &&
		memcmp(ct, text, n) == 0);

	/* A.3 #7 to #11: the carries and the last reduction */
	poly("RFC 8439 A.3 #7", "02000000000000000000000000000000" Z16,
		F16, "03000000000000000000000000000000");
	poly("RFC 8439 A.3 #8", "02000000000000000000000000000000" F16,
		"02000000000000000000000000000000", "03000000000000000000000000000000");
	poly("RFC 8439 A.3 #9", "02000000000000000000000000000000" Z16,
		"fdffffffffffffffffffffffffffffff", "faffffffffffffffffffffffffffffff");
	poly("RFC 8439 A.3 #10", "01000000000000000000000000000000" Z16,
		F16 "f0ffffffffffffffffffffffffffffff" "11000000000000000000000000000000",
		"05000000000000000000000000000000");
	poly("RFC 8439 A.3 #11", "01000000000000000000000000000000" Z16,
		F16 "fbfefefefefefefefefefefefefefefe" "01010101010101010101010101010101",
		Z16);
}

/* every length and alignment: the same answer as aligned, and nothing past the end */
static void
lengths(void)
{
	uchar key[32], nonce[12], ref[256], rtag[16], buf[300], tag[16], aad[40];
	int i, n, al, na;

	for(i = 0; i < 32; i++)
		key[i] = i*7;
	for(i = 0; i < 12; i++)
		nonce[i] = i*13;
	for(i = 0; i < sizeof(aad); i++)
		aad[i] = i*3;
	for(n = 0; n <= 256; n++){
		na = n % 33;
		for(al = 0; al < 4; al++){
			memset(buf, 0xA5, sizeof(buf));
			for(i = 0; i < n; i++)
				buf[4+al+i] = i;
			ccpoly_encrypt(buf+4+al, n, aad, na, tag, key, nonce);
			if(al == 0){
				memmove(ref, buf+4, n);
				memmove(rtag, tag, 16);
			}
			check("alignment", memcmp(ref, buf+4+al, n) == 0 && memcmp(rtag, tag, 16) == 0);
			check("bounds", buf[3+al] == 0xA5 && buf[4+al+n] == 0xA5);
			tag[n%16] ^= 1 << n%8;
			check("forged tag", ccpoly_decrypt(buf+4+al, n, aad, na, tag, key, nonce) < 0 &&
				memcmp(ref, buf+4+al, n) == 0);
			tag[n%16] ^= 1 << n%8;
			if(na > 0){
				aad[na-1] ^= 0x80;
				check("forged aad", ccpoly_decrypt(buf+4+al, n, aad, na, tag, key, nonce) < 0);
				aad[na-1] ^= 0x80;
			}
			check("decrypt", ccpoly_decrypt(buf+4+al, n, aad, na, tag, key, nonce) == 0);
			for(i = 0; i < n; i++)
				if(buf[4+al+i] != (uchar)i)
					break;
			check("text", i == n);
		}
	}
}

static void
filter(void)
{
	static char l[4][40000];
	static uchar v[4][20000];
	uchar tag[16];
	int i, n[4];

	while(scanf("%39999s %39999s %39999s %39999s", l[0], l[1], l[2], l[3]) == 4){
		for(i = 0; i < 4; i++)
			n[i] = unhex(v[i], l[i]);
		ccpoly_encrypt(v[3], n[3], v[2], n[2], tag, v[0], v[1]);
		for(i = 0; i < n[3]; i++)
			printf("%02x", v[3][i]);
		for(i = 0; i < 16; i++)
			printf("%02x", tag[i]);
		printf("\n");
	}
}

int
main(int argc, char **argv)
{
	if(argc > 1){
		filter();
		return 0;
	}
	vectors();
	lengths();
	if(fails == 0)
		printf("test-ccpoly: ok\n");
	return fails != 0;
}
