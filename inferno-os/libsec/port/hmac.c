#include "os.h"
#include <libsec.h>

/*
 * rfc2104.  bsize is the hash's block: 64 for MD5, SHA-1 and SHA-256,
 * 128 for SHA-384 and SHA-512 (hmac_sha384 is from InferNode).  A key
 * longer than a block is refused, as before.
 */
static DigestState*
hmac_x(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s,
	DigestState*(*x)(uchar*, ulong, uchar*, DigestState*), int xlen, int bsize)
{
	int i;
	uchar pad[Digestbsize+1], innerdigest[256];

	if(xlen > sizeof(innerdigest) || bsize > Digestbsize)
		return nil;

	if(klen>bsize)
		return nil;

	/* first time through */
	if(s == nil || s->seeded == 0){
		for(i=0; i<bsize; i++)
			pad[i] = 0x36;
		pad[bsize] = 0;
		for(i=0; i<klen; i++)
			pad[i] ^= key[i];
		s = (*x)(pad, bsize, nil, s);
		if(s == nil)
			return nil;
	}

	s = (*x)(p, len, nil, s);
	if(digest == nil)
		return s;

	/* last time through */
	for(i=0; i<bsize; i++)
		pad[i] = 0x5c;
	pad[bsize] = 0;
	for(i=0; i<klen; i++)
		pad[i] ^= key[i];
	(*x)(nil, 0, innerdigest, s);
	s = (*x)(pad, bsize, nil, nil);
	(*x)(innerdigest, xlen, digest, s);
	secureZero(pad, sizeof(pad));
	secureZero(innerdigest, sizeof(innerdigest));
	return nil;
}

DigestState*
hmac_sha1(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s)
{
	return hmac_x(p, len, key, klen, digest, s, sha1, SHA1dlen, 64);
}

DigestState*
hmac_md5(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s)
{
	return hmac_x(p, len, key, klen, digest, s, md5, MD5dlen, 64);
}

DigestState*
hmac_sha384(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s)
{
	return hmac_x(p, len, key, klen, digest, s, sha384, SHA384dlen, SHA512bsize);
}

DigestState*
hmac_sha256(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s)
{
	return hmac_x(p, len, key, klen, digest, s, sha256, SHA256dlen, 64);
}

DigestState*
hmac_sha512(uchar *p, ulong len, uchar *key, ulong klen, uchar *digest, DigestState *s)
{
	return hmac_x(p, len, key, klen, digest, s, sha512, SHA512dlen, SHA512bsize);
}
