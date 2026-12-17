/*
 * SAE (Simultaneous Authentication of Equals, IEEE 802.11-2020 12.4),
 * the WPA3-Personal authentication, for the station side: group 19
 * (NIST P-256) and the hunting-and-pecking password element.
 *
 *   saepwe        PWE from the password and the two MAC addresses
 *   saecommit     own rand, mask, commit-scalar and commit-element
 *   saewritecommit / saepeercommit
 *                 the Commit bodies (ours out, the AP's in: k, KCK,
 *                 PMK and PMKID)
 *   saewriteconfirm / saecheckconfirm
 *                 the Confirm bodies
 *
 * Checked on the host against the IEEE 802.11-2020 Annex J.10 vectors
 * (the ones hostap's common_module_tests.c uses).  Not done: the
 * hash-to-element PWE (H2E, status 126), which only an AP that
 * refuses hunting-and-pecking needs.
 */
#ifdef SAETEST
#include <lib9.h>
#else
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#endif
#include "libsec.h"
#include "sae.h"

enum {
	Hpk	= 40,		/* hunting-and-pecking: minimum rounds */
};

/* P-256 prime p and group order r, big-endian */
static uchar P[32] = {
	0xff,0xff,0xff,0xff, 0x00,0x00,0x00,0x01, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff,
};
static uchar R[32] = {
	0xff,0xff,0xff,0xff, 0x00,0x00,0x00,0x00, 0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff,
	0xbc,0xe6,0xfa,0xad, 0xa7,0x17,0x9e,0x84, 0xf3,0xb9,0xca,0xc2, 0xfc,0x63,0x25,0x51,
};

/* big-endian 32-byte numbers */
static int
cmp32(uchar *a, uchar *b)
{
	int i;

	for(i = 0; i < 32; i++)
		if(a[i] != b[i])
			return a[i] < b[i] ? -1 : 1;
	return 0;
}

/* r = (a + b) mod R, a and b < R */
static void
addmodr(uchar *r, uchar *a, uchar *b)
{
	uchar t[32];
	int i, c, carry;

	carry = 0;
	for(i = 31; i >= 0; i--){
		c = a[i] + b[i] + carry;
		t[i] = c;
		carry = c >> 8;
	}
	if(carry || cmp32(t, R) >= 0){
		c = 0;
		for(i = 31; i >= 0; i--){
			c = t[i] - R[i] - c;
			t[i] = c;
			c = (c >> 8) & 1;
		}
	}
	memmove(r, t, 32);
}

static int
small(uchar *a)		/* a < 2 */
{
	int i;

	for(i = 0; i < 31; i++)
		if(a[i] != 0)
			return 0;
	return a[31] < 2;
}

/*
 * KDF-Hash-Length (12.7.1.6.2) with SHA-256: the concatenation of
 * HMAC(key, i || label || context || bits), i and bits 16-bit LE.
 */
void
kdfsha256(uchar *out, int bits, uchar *key, int nkey, char *label, uchar *ctx, int nctx)
{
	uchar h[SHA256dlen], b[2];
	DigestState *s;
	int i, n, nout;

	nout = bits/8;
	b[0] = bits;
	b[1] = bits >> 8;
	for(i = 1, n = 0; n < nout; i++, n += SHA256dlen){
		uchar ib[2];

		ib[0] = i;
		ib[1] = i >> 8;
		s = hmac_sha256(ib, 2, key, nkey, nil, nil);
		s = hmac_sha256((uchar*)label, strlen(label), key, nkey, nil, s);
		s = hmac_sha256(ctx, nctx, key, nkey, nil, s);
		hmac_sha256(b, 2, key, nkey, h, s);
		memmove(out+n, h, nout-n < SHA256dlen ? nout-n : SHA256dlen);
	}
	memset(h, 0, sizeof h);
}

/*
 * 12.4.4.2.2: PWE by hunting and pecking.  own and peer are the MAC
 * addresses; the result does not depend on which is which.
 */
int
saepwe(Sae *s, uchar own[6], uchar peer[6], uchar *pw, int npw)
{
	uchar addrs[12], seed[SHA256dlen], val[32], fx[32], fseed[SHA256dlen];
	uchar *msg, ctr;
	ECpoint pt;
	int found;

	if(memcmp(own, peer, 6) > 0){
		memmove(addrs, own, 6);
		memmove(addrs+6, peer, 6);
	}else{
		memmove(addrs, peer, 6);
		memmove(addrs+6, own, 6);
	}
	msg = malloc(npw+1);
	if(msg == nil)
		return -1;
	memmove(msg, pw, npw);
	found = 0;
	for(ctr = 1; ctr <= Hpk || !found; ctr++){
		if(ctr == 0)		/* 255 rounds with no point: give up */
			break;
		msg[npw] = ctr;
		hmac_sha256(msg, npw+1, addrs, 12, seed, nil);
		kdfsha256(val, 256, seed, sizeof seed, "SAE Hunting and Pecking", P, 32);
		/* every round does the same work, found or not */
		if(p256_lift_x(val, &pt) == 0 && !found){
			memmove(fx, val, 32);
			memmove(fseed, seed, sizeof seed);
			memmove(&s->pwe, &pt, sizeof pt);
			found = 1;
		}
	}
	memset(msg, 0, npw+1);
	free(msg);
	memset(seed, 0, sizeof seed);
	memset(val, 0, sizeof val);
	if(!found)
		return -1;
	if((s->pwe.y[31] & 1) != (fseed[SHA256dlen-1] & 1))
		p256_neg(&s->pwe, &s->pwe);
	memset(fseed, 0, sizeof fseed);
	memset(fx, 0, sizeof fx);
	return 0;
}

static void
randscalar(uchar *k)
{
	do
		genrandom(k, 32);
	while(small(k) || cmp32(k, R) >= 0);
}

/*
 * 12.4.5.3: rand and mask in [2, r), commit-scalar = (rand + mask)
 * mod r (at least 2), commit-element = -(mask * PWE).  rand and mask
 * are random when nil (the test vectors pass them).
 */
int
saecommit(Sae *s, uchar *rand, uchar *mask)
{
	ECpoint e;
	int i;

	for(i = 0; i < 16; i++){
		if(rand != nil)
			memmove(s->rand, rand, 32);
		else
			randscalar(s->rand);
		if(mask != nil)
			memmove(s->mask, mask, 32);
		else
			randscalar(s->mask);
		addmodr(s->scalar, s->rand, s->mask);
		if(small(s->scalar)){
			if(rand != nil)
				return -1;
			continue;
		}
		if(p256_mul(&e, s->mask, &s->pwe) < 0)
			return -1;
		p256_neg(&s->elem, &e);
		memset(s->mask, 0, 32);
		s->sc = 0;
		return 0;
	}
	return -1;
}

/* group (LE16), anti-clogging token, scalar, element */
int
saewritecommit(Sae *s, uchar *buf, uchar *tok, int ntok)
{
	uchar *p;

	p = buf;
	*p++ = SaeGroup;
	*p++ = SaeGroup >> 8;
	if(ntok > 0){
		memmove(p, tok, ntok);
		p += ntok;
	}
	memmove(p, s->scalar, 32);
	p += 32;
	memmove(p, s->elem.x, 32);
	memmove(p+32, s->elem.y, 32);
	p += 64;
	return p - buf;
}

/*
 * The AP's Commit body (12.4.5.4): check it, then k = x(rand *
 * (scalar_p * PWE + element_p)), keyseed = HMAC(0^32, k), and
 * KCK || PMK = KDF-512(keyseed, "SAE KCK and PMK", (scalar + scalar_p)
 * mod r); PMKID is the first 16 bytes of that sum.
 */
int
saepeercommit(Sae *s, uchar *body, int n)
{
	uchar zero[32], keyseed[SHA256dlen], sum[32], kp[64];
	ECpoint t, k;

	if(n < 2+32+64)
		return SaeBadlen;
	if((body[0] | body[1]<<8) != SaeGroup)
		return SaeBadgroup;
	body += 2;
	memmove(s->pscalar, body, 32);
	memmove(s->pelem.x, body+32, 32);
	memmove(s->pelem.y, body+64, 32);
	if(small(s->pscalar) || cmp32(s->pscalar, R) >= 0)
		return SaeBadscalar;
	if(cmp32(s->pelem.x, P) >= 0 || cmp32(s->pelem.y, P) >= 0 || !p256_on_curve(&s->pelem))
		return SaeBadelem;
	/* our own Commit reflected back */
	if(cmp32(s->pscalar, s->scalar) == 0 && memcmp(&s->pelem, &s->elem, sizeof(ECpoint)) == 0)
		return SaeReflect;
	if(p256_mul(&t, s->pscalar, &s->pwe) < 0 || p256_add(&t, &t, &s->pelem) < 0)
		return SaeBadelem;
	if(p256_mul(&k, s->rand, &t) < 0)
		return SaeBadelem;
	memset(zero, 0, sizeof zero);
	hmac_sha256(k.x, 32, zero, sizeof zero, keyseed, nil);
	addmodr(sum, s->scalar, s->pscalar);
	kdfsha256(kp, 512, keyseed, sizeof keyseed, "SAE KCK and PMK", sum, 32);
	memmove(s->kck, kp, 32);
	memmove(s->pmk, kp+32, 32);
	memmove(s->pmkid, sum, 16);
	memset(kp, 0, sizeof kp);
	memset(keyseed, 0, sizeof keyseed);
	memset(&k, 0, sizeof k);
	memset(s->rand, 0, 32);
	return 0;
}

/* confirm = HMAC(KCK, send-confirm || scalar || element || scalar' || element') */
static void
confirm(Sae *s, uchar *out, int sc, uchar *s1, ECpoint *e1, uchar *s2, ECpoint *e2)
{
	uchar b[2];
	DigestState *d;

	b[0] = sc;
	b[1] = sc >> 8;
	d = hmac_sha256(b, 2, s->kck, 32, nil, nil);
	d = hmac_sha256(s1, 32, s->kck, 32, nil, d);
	d = hmac_sha256(e1->x, 32, s->kck, 32, nil, d);
	d = hmac_sha256(e1->y, 32, s->kck, 32, nil, d);
	d = hmac_sha256(s2, 32, s->kck, 32, nil, d);
	d = hmac_sha256(e2->x, 32, s->kck, 32, nil, d);
	hmac_sha256(e2->y, 32, s->kck, 32, out, d);
}

/* send-confirm (LE16) || confirm */
int
saewriteconfirm(Sae *s, uchar *buf)
{
	s->sc++;
	buf[0] = s->sc;
	buf[1] = s->sc >> 8;
	confirm(s, buf+2, s->sc, s->scalar, &s->elem, s->pscalar, &s->pelem);
	return 2+32;
}

int
saecheckconfirm(Sae *s, uchar *body, int n)
{
	uchar want[32];
	int i, d;

	if(n < 2+32)
		return SaeBadlen;
	confirm(s, want, body[0] | body[1]<<8, s->pscalar, &s->pelem, s->scalar, &s->elem);
	d = 0;
	for(i = 0; i < 32; i++)
		d |= want[i] ^ body[2+i];
	return d == 0 ? 0 : SaeBadconfirm;
}
