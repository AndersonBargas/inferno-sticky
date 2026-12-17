/*
 * A small WPA2/WPA3-Personal supplicant for the Espressif WiFi blob.
 *
 * The blob calls the supplicant through `struct wpa_funcs` (wpacb.S has
 * the windowed entry points; the ones that do real work land here).  It
 * follows ESP-IDF 5.5's esp_supplicant (esp_wpa_main.c, rsn_supp/wpa.c,
 * esp_wpas_glue.c, esp_wpa3.c) step by step, for the cases we need: RSN,
 * PSK, PSK-SHA256 or SAE (sae.c, with WIFISAE=1), CCMP pairwise, CCMP
 * or TKIP group, PMF (MFPC, IGTK) when the blob negotiates it, no PMKSA
 * cache.
 *
 *   wpa_sta_init        register the EAPOL tx-done callback
 *   wpa_sta_connect     RSN IE for the association request, PMK
 *                       (PBKDF2 of the profile's passphrase), then
 *                       esp_wifi_sta_connect_internal(bssid)
 *   wpa_sta_rx_eapol    4-way handshake (1/4 -> 2/4, 3/4 -> 4/4) and
 *                       the group key handshake (1/2 -> 2/2)
 *   eapol tx done       after 4/4 left: install PTK and GTK, then
 *                       esp_wifi_auth_done_internal()
 *   wpa_parse_wpa_ie    RSN/WPA IE parser for the scan (auth mode)
 *
 * Crypto comes from libsec: hmac_sha1 (PRF, MIC, PBKDF2) and AES (key
 * unwrap).  Not checked yet: the AP's RSN IE in 3/4 against the beacon's
 * (hostap's wpa_supplicant_validate_ie), which guards against a
 * downgrade by a forged 3/4.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "libsec.h"
#include "sae.h"

extern ulong	wifi_callw(void*, ulong*);
extern void	wifi_osi_log(char*, ...);

/* blob API (windowed: always through wifi_callw) */
extern int	esp_wifi_internal_tx(int, void*, int);
extern int	esp_wifi_set_appie_internal(int, uchar*, int, int);
extern int	esp_wifi_set_sta_key_internal(int, uchar*, int, int, uchar*, ulong, uchar*, ulong, int);
extern int	esp_wifi_auth_done_internal(void);
extern int	esp_wifi_sta_connect_internal(uchar*);
extern int	esp_wifi_sta_prof_is_rsn_internal(void);
extern int	esp_wifi_sta_get_prof_authmode_internal(void);
extern int	esp_wifi_sta_get_pairwise_cipher_internal(void);
extern int	esp_wifi_sta_get_group_cipher_internal(void);
extern uchar*	esp_wifi_sta_get_prof_password_internal(void);
extern void*	esp_wifi_sta_get_prof_ssid_internal(void);
extern int	esp_wifi_get_macaddr_internal(int, uchar*);
extern int	esp_wifi_register_eapol_txdonecb_internal(void*);
extern int	esp_wifi_deauthenticate_internal(int);
extern uchar*	esp_wifi_sta_get_ap_info_prof_pmk_internal(void);
extern int	esp_wifi_sta_get_reset_nvs_pmk_internal(void);
extern int	esp_wifi_sta_set_reset_nvs_pmk_internal(int);
extern int	esp_wifi_sta_update_ap_info_internal(void);
extern int	esp_wifi_sta_pmf_enabled(void);
extern int	esp_wifi_set_igtk_internal(int, uchar*);

extern void	wpacb_eapol_txcb(void);	/* windowed entry, wpacb.S */

enum {
	/* supplicant bit sets (hostap defs.h) */
	CIPHER_NONE	= 1<<0,
	CIPHER_TKIP	= 1<<1,
	CIPHER_CCMP	= 1<<3,
	CIPHER_CMAC	= 1<<5,
	CIPHER_WEP40	= 1<<7,
	CIPHER_WEP104	= 1<<8,
	CIPHER_GCMP	= 1<<11,
	CIPHER_GCMP256	= 1<<12,
	KM_8021X	= 1<<0,
	KM_PSK		= 1<<1,
	KM_FT_8021X	= 1<<5,
	KM_FT_PSK	= 1<<6,
	KM_8021X_SHA256	= 1<<7,
	KM_PSK_SHA256	= 1<<8,
	KM_SAE		= 1<<10,
	KM_FT_SAE	= 1<<11,
	KM_OWE		= 1<<22,
	KM_SAE_EXT	= 1<<26,
	PROTO_WPA	= 1<<0,
	PROTO_RSN	= 1<<1,

	/* public wifi_cipher_type_t */
	PUB_NONE = 0, PUB_WEP40, PUB_WEP104, PUB_TKIP, PUB_CCMP, PUB_TKIP_CCMP,
	PUB_CMAC128, PUB_SMS4, PUB_GCMP, PUB_GCMP256, PUB_GMAC128, PUB_GMAC256,
	PUB_UNKNOWN,

	/* enum wpa_alg (esp_wifi_driver.h) */
	ALG_TKIP	= 2,
	ALG_CCMP	= 3,

	/* enum key_flag */
	KF_RX		= 1<<2,
	KF_TX		= 1<<3,
	KF_GROUP	= 1<<4,
	KF_PAIRWISE	= 1<<5,

	APPIE_RSN	= 4,
	AUTH_OPEN	= 0,
	AUTH_WPA2_PSK_SHA256 = 8,	/* the blob's internal auth modes (esp_wifi_driver.h) */
	AUTH_WPA3_PSK	= 9,

	/* EAPOL-Key key_info */
	KI_VER		= 7,
	KI_PAIRWISE	= 1<<3,
	KI_IDXSHIFT	= 4,
	KI_IDX		= 3<<4,
	KI_INSTALL	= 1<<6,
	KI_ACK		= 1<<7,
	KI_MIC		= 1<<8,
	KI_SECURE	= 1<<9,
	KI_ERROR	= 1<<10,
	KI_REQUEST	= 1<<11,
	KI_ENCDATA	= 1<<12,

	/* EAPOL-Key frame (16-byte MIC), offsets after the 802.1X header */
	HDR		= 4,
	K_TYPE		= 0,
	K_INFO		= 1,
	K_LEN		= 3,
	K_REPLAY	= 5,
	K_NONCE		= 13,
	K_IV		= 45,
	K_RSC		= 61,
	K_ID		= 69,
	K_MIC		= 77,
	K_DLEN		= 93,
	K_DATA		= 95,

	ETHLEN		= 14,
	PMKLEN		= 32,
	NONCELEN	= 32,

	/* our state, like hostap's wpa_states */
	S_IDLE = 0, S_ASSOC, S_4WAY1, S_4WAY3, S_GROUP, S_DONE,
};

typedef struct Wsm Wsm;
struct Wsm {
	int	state;
	uchar	own[6];
	uchar	bssid[6];
	int	pairwise;		/* CIPHER_* */
	int	group;
	uchar	pmk[PMKLEN];
	uchar	anonce[NONCELEN];
	uchar	snonce[NONCELEN];
	int	renew_snonce;
	uchar	kck[16], kek[16], tk[32];	/* PTK */
	int	tklen;
	uchar	replay[8];
	int	replayset;
	int	pending44;		/* 4/4 sent, waiting for its tx done */
	int	installptk;
	uchar	gtk[32];
	int	gtklen, gtkidx, gtktx;
	uchar	gtkrsc[8];
	int	havegtk;
	int	pmf;		/* 802.11w negotiated: MFPC in our IE, IGTK */
	int	akm;		/* KM_PSK, KM_PSK_SHA256 or KM_SAE */
	uchar	ie[2+64];		/* [0..1] reserved, RSN IE at +2 (IDF layout) */
	int	ielen;
	ulong	nrx, ntx, ninstall;
};
static Wsm sm;

static ulong
blob(void *fn, ulong a0, ulong a1, ulong a2, ulong a3, ulong a4, ulong a5)
{
	ulong a[13];

	memset(a, 0, sizeof a);
	a[0] = a0; a[1] = a1; a[2] = a2; a[3] = a3; a[4] = a4; a[5] = a5;
	return wifi_callw(fn, a);
}

static ushort
be16(uchar *p)
{
	return p[0]<<8 | p[1];
}

static void
pbe16(uchar *p, int v)
{
	p[0] = v>>8;
	p[1] = v;
}

static void
hwrandom(uchar *p, int n)
{
	ulong r;

	while(n > 0){
		microdelay(2);
		r = *(volatile ulong*)0x6003507C;	/* WDEV_RND_REG: RF noise */
		r ^= (ulong)clockus();
		while(n > 0 && r != 0){
			*p++ = r;
			r >>= 8;
			n--;
		}
	}
}

/* ---- crypto --------------------------------------------------------- */

static void
hmac1(uchar *key, int klen, uchar *data, int n, uchar out[SHA1dlen])
{
	hmac_sha1(data, n, key, klen, out, nil);
}

/* IEEE 802.11 PRF with HMAC-SHA1: label || 0 || data || counter */
static void
prf_sha1(uchar *key, int klen, char *label, uchar *data, int dlen, uchar *out, int olen)
{
	uchar buf[128], d[SHA1dlen];
	int l, n, pos, i;

	l = strlen(label);
	memmove(buf, label, l);
	buf[l] = 0;
	memmove(buf+l+1, data, dlen);
	n = l + 1 + dlen;
	for(pos = 0, i = 0; pos < olen; i++){
		buf[n] = i;
		hmac1(key, klen, buf, n+1, d);
		memmove(out+pos, d, olen-pos < SHA1dlen ? olen-pos : SHA1dlen);
		pos += SHA1dlen;
	}
	memset(buf, 0, sizeof buf);
}

static void
xorblk(uchar *a, uchar *b)
{
	int i;

	for(i = 0; i < 16; i++)
		a[i] ^= b[i];
}

/* AES-128-CMAC (RFC 4493), the EAPOL-Key MIC of descriptor versions 0 and 3 */
static void
dbl(uchar *b)
{
	int i, c;

	c = b[0] & 0x80;
	for(i = 0; i < 15; i++)
		b[i] = b[i]<<1 | b[i+1]>>7;
	b[15] <<= 1;
	if(c)
		b[15] ^= 0x87;
}

static void
cmac(uchar *key, uchar *data, int n, uchar out[16])
{
	AESstate s;
	uchar k1[16], x[16], last[16];
	int i, nb, full;

	setupAESstate(&s, key, 16, nil);
	memset(x, 0, 16);
	aesEncryptBlock(&s, x, k1);
	dbl(k1);			/* K1 */
	nb = (n + 15) / 16;
	full = n > 0 && n % 16 == 0;
	if(nb == 0)
		nb = 1;
	for(i = 0; i < nb-1; i++){
		xorblk(x, data+16*i);
		aesEncryptBlock(&s, x, x);
	}
	memset(last, 0, 16);
	memmove(last, data+16*(nb-1), n - 16*(nb-1));
	if(!full){
		last[n - 16*(nb-1)] = 0x80;
		dbl(k1);		/* K2 */
	}
	xorblk(last, k1);
	xorblk(x, last);
	aesEncryptBlock(&s, x, out);
	memset(&s, 0, sizeof s);
	memset(k1, 0, sizeof k1);
}

/* the EAPOL-Key MIC: HMAC-SHA1 (version 2) or AES-CMAC (0 and 3) */
static void
keymic(int ver, uchar *kck, uchar *data, int n, uchar mic[16])
{
	uchar h[SHA1dlen];

	if(ver == 2){
		hmac1(kck, 16, data, n, h);
		memmove(mic, h, 16);
	}else
		cmac(kck, data, n, mic);
}

/* PBKDF2-HMAC-SHA1 (IEEE 802.11 PSK): 4096 rounds, 32 bytes */
static void
pbkdf2_sha1(char *pass, uchar *ssid, int ssidlen, uchar *out)
{
	uchar salt[36], u[SHA1dlen], t[SHA1dlen];
	int blk, i, j, plen;

	plen = strlen(pass);
	for(blk = 1; blk <= 2; blk++){
		memmove(salt, ssid, ssidlen);
		salt[ssidlen] = 0; salt[ssidlen+1] = 0; salt[ssidlen+2] = 0; salt[ssidlen+3] = blk;
		hmac1((uchar*)pass, plen, salt, ssidlen+4, u);
		memmove(t, u, SHA1dlen);
		for(i = 1; i < 4096; i++){
			hmac1((uchar*)pass, plen, u, SHA1dlen, u);
			for(j = 0; j < SHA1dlen; j++)
				t[j] ^= u[j];
		}
		memmove(out + (blk-1)*SHA1dlen, t, blk == 1 ? SHA1dlen : PMKLEN - SHA1dlen);
	}
	memset(t, 0, sizeof t);
	memset(u, 0, sizeof u);
}

/* RFC 3394 AES key unwrap; n = input length (multiple of 8, >= 24) */
static int
aes_unwrap(uchar *kek, uchar *in, int n, uchar *out)
{
	AESstate s;
	uchar a[8], b[16], zero[16];
	int i, j, m;
	ulong t;

	m = n/8 - 1;
	memmove(a, in, 8);
	memmove(out, in+8, m*8);
	memset(zero, 0, sizeof zero);
	setupAESstate(&s, kek, 16, zero);
	for(j = 5; j >= 0; j--)
		for(i = m; i >= 1; i--){
			t = m*j + i;
			memmove(b, a, 8);
			b[7] ^= t; b[6] ^= t>>8; b[5] ^= t>>16; b[4] ^= t>>24;
			memmove(b+8, out + (i-1)*8, 8);
			memset(s.ivec, 0, AESbsize);
			aesCBCdecrypt(b, 16, &s);	/* one block, zero IV: plain AES-1 */
			memmove(a, b, 8);
			memmove(out + (i-1)*8, b+8, 8);
		}
	memset(&s, 0, sizeof s);
	for(i = 0; i < 8; i++)
		if(a[i] != 0xA6)
			return -1;
	return 0;
}

/* ---- IEs ------------------------------------------------------------ */

static int
suite2cipher(uchar *s)
{
	if(s[0] != 0x00 || s[1] != 0x0F || s[2] != 0xAC)
		if(!(s[0] == 0x00 && s[1] == 0x50 && s[2] == 0xF2))
			return 0;
	switch(s[3]){
	case 0: return CIPHER_NONE;
	case 1: return CIPHER_WEP40;
	case 2: return CIPHER_TKIP;
	case 4: return CIPHER_CCMP;
	case 5: return CIPHER_WEP104;
	case 6: return CIPHER_CMAC;
	case 8: return CIPHER_GCMP;
	case 9: return CIPHER_GCMP256;
	}
	return 0;
}

static int
suite2akm(uchar *s, int wpa)
{
	if(wpa){
		if(s[0] != 0x00 || s[1] != 0x50 || s[2] != 0xF2)
			return 0;
		return s[3] == 1 ? KM_8021X : s[3] == 2 ? KM_PSK : 0;
	}
	if(s[0] != 0x00 || s[1] != 0x0F || s[2] != 0xAC)
		return 0;
	switch(s[3]){
	case 1: return KM_8021X;
	case 2: return KM_PSK;
	case 3: return KM_FT_8021X;
	case 4: return KM_FT_PSK;
	case 5: return KM_8021X_SHA256;
	case 6: return KM_PSK_SHA256;
	case 8: return KM_SAE;
	case 9: return KM_FT_SAE;
	case 18: return KM_OWE;
	case 24: return KM_SAE_EXT;
	}
	return 0;
}

typedef struct Iedata Iedata;
struct Iedata {
	int	proto, pairwise, group, keymgmt, caps, mgmtgroup;
	int	rsnxe;
};

/* hostap wpa_parse_wpa_ie_rsn / _wpa, with their defaults */
static int
parseie(uchar *ie, int len, Iedata *d)
{
	uchar *p, *e;
	int n, i, wpa;

	memset(d, 0, sizeof *d);
	if(len < 2 || ie[1] + 2 > len)
		return -1;
	e = ie + 2 + ie[1];
	if(ie[0] == 0x30){
		wpa = 0;
		d->proto = PROTO_RSN;
		d->pairwise = CIPHER_CCMP;
		d->group = CIPHER_CCMP;
		d->keymgmt = KM_8021X;
		d->mgmtgroup = CIPHER_CMAC;
		p = ie + 2;
		if(e - p < 2 || be16(p) != 0x0100)	/* version 1, little endian */
			return -1;
		p += 2;
	}else if(ie[0] == 0xF4){
		/* RSNXE (hostap wpa_parse_wpa_ie_rsnxe): the AP's extended
		 * capabilities, e.g. SAE hash-to-element.  We never insist on
		 * H2E, so any RSNXE is acceptable. */
		if(ie[1] < 1)
			return -1;
		d->rsnxe = ie[2];
		return 0;
	}else if(ie[0] == 0xDD && ie[1] >= 6 && ie[2] == 0x00 && ie[3] == 0x50 && ie[4] == 0xF2 && ie[5] == 1){
		wpa = 1;
		d->proto = PROTO_WPA;
		d->pairwise = CIPHER_TKIP;
		d->group = CIPHER_TKIP;
		d->keymgmt = KM_8021X;
		p = ie + 6;
		if(e - p < 2 || p[0] != 1 || p[1] != 0)
			return -1;
		p += 2;
	}else
		return -1;
	if(e - p >= 4){
		d->group = suite2cipher(p);
		p += 4;
	}else if(e - p > 0)
		return -1;
	if(e - p >= 2){
		n = p[0] | p[1]<<8;
		p += 2;
		if(n == 0 || e - p < 4*n)
			return -1;
		d->pairwise = 0;
		for(i = 0; i < n; i++, p += 4)
			d->pairwise |= suite2cipher(p);
	}else if(e - p == 1)
		return -1;
	if(e - p >= 2){
		n = p[0] | p[1]<<8;
		p += 2;
		if(n == 0 || e - p < 4*n)
			return -1;
		d->keymgmt = 0;
		for(i = 0; i < n; i++, p += 4)
			d->keymgmt |= suite2akm(p, wpa);
	}else if(e - p == 1)
		return -1;
	if(!wpa && e - p >= 2){
		d->caps = p[0] | p[1]<<8;
		p += 2;
	}
	return 0;
}

static int
cipher2pub(int c)
{
	switch(c){
	case CIPHER_NONE: return PUB_NONE;
	case CIPHER_WEP40: return PUB_WEP40;
	case CIPHER_WEP104: return PUB_WEP104;
	case CIPHER_TKIP: return PUB_TKIP;
	case CIPHER_CCMP: return PUB_CCMP;
	case CIPHER_CCMP|CIPHER_TKIP: return PUB_TKIP_CCMP;
	case CIPHER_CMAC: return PUB_CMAC128;
	case CIPHER_GCMP: return PUB_GCMP;
	case CIPHER_GCMP256: return PUB_GCMP256;
	}
	return PUB_UNKNOWN;
}

/* our RSN IE: version 1, group from the AP, CCMP pairwise, PSK, MFPC if PMF */
static int
genrsnie(uchar *p)
{
	uchar *q;

	q = p;
	*q++ = 0x30;
	*q++ = 0;
	*q++ = 1; *q++ = 0;
	*q++ = 0x00; *q++ = 0x0F; *q++ = 0xAC; *q++ = sm.group == CIPHER_TKIP ? 2 : 4;
	*q++ = 1; *q++ = 0;
	*q++ = 0x00; *q++ = 0x0F; *q++ = 0xAC; *q++ = 4;
	*q++ = 1; *q++ = 0;
	*q++ = 0x00; *q++ = 0x0F; *q++ = 0xAC;
	*q++ = sm.akm == KM_SAE ? 8 : sm.akm == KM_PSK_SHA256 ? 6 : 2;
	/* RSN capabilities: MFPC when the blob negotiated PMF (802.11w)
	 * with an AP that offers it.  Then, as IDF's wpa_gen_wpa_ie_rsn,
	 * a PMKID count of 0 and the group management cipher
	 * (BIP-CMAC-128) follow. */
	*q++ = sm.pmf ? (sm.akm == KM_SAE ? 0xC0 : 0x80) : 0; *q++ = 0;	/* SAE: MFPR too, as IDF */
	if(sm.pmf){
		*q++ = 0; *q++ = 0;
		*q++ = 0x00; *q++ = 0x0F; *q++ = 0xAC; *q++ = 6;
	}
	p[1] = q - p - 2;
	return q - p;
}

/* ---- EAPOL ---------------------------------------------------------- */

/* build and send an EAPOL-Key frame; key points at the 95-byte body */
static int
sendkey(int info, uchar *replay, uchar *nonce, uchar *data, int dlen)
{
	uchar f[ETHLEN + HDR + K_DATA + 64], mic[16];
	uchar *h, *k;
	int n;

	if(dlen > 64)
		return -1;
	memset(f, 0, sizeof f);
	memmove(f, sm.bssid, 6);
	memmove(f+6, sm.own, 6);
	f[12] = 0x88; f[13] = 0x8E;
	h = f + ETHLEN;
	n = K_DATA + dlen;
	h[0] = 1;			/* 802.1X-2001, as IDF's DEFAULT_EAPOL_VERSION */
	h[1] = 3;			/* EAPOL-Key */
	pbe16(h+2, n);
	k = h + HDR;
	k[K_TYPE] = 2;			/* RSN */
	pbe16(k+K_INFO, info);
	pbe16(k+K_LEN, 0);
	memmove(k+K_REPLAY, replay, 8);
	if(nonce != nil)
		memmove(k+K_NONCE, nonce, NONCELEN);
	pbe16(k+K_DLEN, dlen);
	if(dlen)
		memmove(k+K_DATA, data, dlen);
	if(info & KI_MIC){
		keymic(info & KI_VER, sm.kck, h, HDR+n, mic);
		memmove(k+K_MIC, mic, 16);
	}
	sm.ntx++;
	return (int)blob((void*)esp_wifi_internal_tx, 0, (ulong)f, ETHLEN+HDR+n, 0, 0, 0);
}

static int
checkmic(uchar *h, int flen)
{
	uchar save[16], mic[16];
	uchar *k;

	k = h + HDR;
	memmove(save, k+K_MIC, 16);
	memset(k+K_MIC, 0, 16);
	keymic(be16(k+K_INFO) & KI_VER, sm.kck, h, flen, mic);
	memmove(k+K_MIC, save, 16);
	return memcmp(save, mic, 16) == 0 ? 0 : -1;
}

static void
derive_ptk(void)
{
	uchar d[6+6+NONCELEN+NONCELEN], ptk[64];
	int c, n;

	c = memcmp(sm.own, sm.bssid, 6);
	memmove(d, c < 0 ? sm.own : sm.bssid, 6);
	memmove(d+6, c < 0 ? sm.bssid : sm.own, 6);
	c = memcmp(sm.snonce, sm.anonce, NONCELEN);
	memmove(d+12, c < 0 ? sm.snonce : sm.anonce, NONCELEN);
	memmove(d+12+NONCELEN, c < 0 ? sm.anonce : sm.snonce, NONCELEN);
	sm.tklen = sm.pairwise == CIPHER_TKIP ? 32 : 16;
	n = 32 + sm.tklen;
	if(sm.akm == KM_SAE || sm.akm == KM_PSK_SHA256)	/* KDF-SHA256, 12.7.1.7.2 */
		kdfsha256(ptk, 8*n, sm.pmk, PMKLEN, "Pairwise key expansion", d, sizeof d);
	else
		prf_sha1(sm.pmk, PMKLEN, "Pairwise key expansion", d, sizeof d, ptk, n);
	memmove(sm.kck, ptk, 16);
	memmove(sm.kek, ptk+16, 16);
	memmove(sm.tk, ptk+32, sm.tklen);
	memset(ptk, 0, sizeof ptk);
}

/*
 * IGTK KDE (00-0F-AC:9): key id (2), IPN (6), IGTK (16), the layout of
 * the blob's wifi_wpa_igtk_t, which esp_wifi_set_igtk_internal takes
 * (IDF wpa_supplicant_install_igtk).
 */
static void
findigtk(uchar *p, int n)
{
	uchar *e, igtk[2+6+32];
	int l;

	if(!sm.pmf)
		return;
	e = p + n;
	while(e - p >= 2){
		if(p[0] == 0xDD && p[1] == 0)
			break;
		l = p[1];
		if(p + 2 + l > e)
			break;
		if(p[0] == 0xDD && l >= 4+2+6+16 && l <= 4+2+6+32 && p[2] == 0x00 && p[3] == 0x0F && p[4] == 0xAC && p[5] == 9){
			memset(igtk, 0, sizeof igtk);
			memmove(igtk, p+6, l-4);
			blob((void*)esp_wifi_set_igtk_internal, 0, (ulong)igtk, 0, 0, 0, 0);
			wifi_osi_log("wpa: IGTK %d", p[6] | p[7]<<8);
			memset(igtk, 0, sizeof igtk);
			return;
		}
		p += 2 + l;
	}
	wifi_osi_log("wpa: PMF but no IGTK");
}

/* GTK KDE (00-0F-AC:1) in decrypted key data */
static int
findgtk(uchar *p, int n)
{
	uchar *e;
	int l;

	e = p + n;
	while(e - p >= 2){
		if(p[0] == 0xDD && p[1] == 0)	/* padding */
			break;
		l = p[1];
		if(p + 2 + l > e)
			break;
		if(p[0] == 0xDD && l >= 6 && p[2] == 0x00 && p[3] == 0x0F && p[4] == 0xAC && p[5] == 1){
			sm.gtklen = l - 6;
			if(sm.gtklen <= 0 || sm.gtklen > 32)
				return -1;
			sm.gtkidx = p[6] & 3;
			sm.gtktx = (p[6] >> 2) & 1;
			memmove(sm.gtk, p+8, sm.gtklen);
			return 0;
		}
		p += 2 + l;
	}
	return -1;
}

static int
decryptdata(uchar *k, int info, int *dlen)
{
	uchar buf[256];
	int n;

	n = *dlen;
	if(!(info & KI_ENCDATA))
		return 0;
	if(n < 24 || n % 8 || n > sizeof buf + 8)
		return -1;
	if(aes_unwrap(sm.kek, k+K_DATA, n, buf) < 0)
		return -1;
	memmove(k+K_DATA, buf, n-8);
	*dlen = n - 8;
	memset(buf, 0, sizeof buf);
	return 0;
}

static void
installgtk(void)
{
	uchar key[32];
	int alg;

	alg = sm.group == CIPHER_TKIP ? ALG_TKIP : ALG_CCMP;
	memmove(key, sm.gtk, sm.gtklen);
	if(sm.group == CIPHER_TKIP && sm.gtklen == 32){	/* swap Tx/Rx MIC keys, as IDF */
		memmove(key+16, sm.gtk+24, 8);
		memmove(key+24, sm.gtk+16, 8);
	}
	{
		ulong a[13];

		memset(a, 0, sizeof a);
		a[0] = alg; a[1] = (ulong)sm.bssid; a[2] = sm.gtkidx; a[3] = 0;
		a[4] = (ulong)sm.gtkrsc; a[5] = 6;
		a[6] = (ulong)key; a[7] = sm.gtklen; a[8] = KF_GROUP|KF_RX;
		wifi_callw((void*)esp_wifi_set_sta_key_internal, a);
	}
	sm.ninstall++;
	memset(key, 0, sizeof key);
	wifi_osi_log("wpa: GTK installed (idx %d, %d bytes)", sm.gtkidx, sm.gtklen);
}

static void
installptk(void)
{
	uchar seq[8];
	ulong a[13];

	memset(seq, 0, sizeof seq);
	memset(a, 0, sizeof a);
	a[0] = sm.pairwise == CIPHER_TKIP ? ALG_TKIP : ALG_CCMP;
	a[1] = (ulong)sm.bssid; a[2] = 0; a[3] = 1;
	a[4] = (ulong)seq; a[5] = 8;
	a[6] = (ulong)sm.tk; a[7] = sm.tklen; a[8] = KF_PAIRWISE|KF_RX|KF_TX;
	wifi_callw((void*)esp_wifi_set_sta_key_internal, a);
	sm.ninstall++;
	wifi_osi_log("wpa: PTK installed");
}

static void
fail(char *why)
{
	wifi_osi_log("wpa: handshake failed: %s; deauth", why);
	sm.state = S_ASSOC;
	blob((void*)esp_wifi_deauthenticate_internal, 1, 0, 0, 0, 0, 0);	/* UNSPECIFIED */
}

static void
msg1of4(uchar *k, int info)
{
	sm.state = S_4WAY1;
	if(sm.renew_snonce){
		hwrandom(sm.snonce, NONCELEN);
		sm.renew_snonce = 0;
	}
	memmove(sm.anonce, k+K_NONCE, NONCELEN);
	derive_ptk();
	if(sendkey((info & KI_VER) | KI_PAIRWISE | KI_MIC, k+K_REPLAY, sm.snonce, sm.ie+2, sm.ielen) < 0)
		fail("send 2/4");
	else
		wifi_osi_log("wpa: 1/4 -> 2/4");
}

static void
msg3of4(uchar *k, int info, int dlen)
{
	sm.state = S_4WAY3;
	if(memcmp(sm.anonce, k+K_NONCE, NONCELEN) != 0){
		fail("ANonce changed in 3/4");
		return;
	}
	if(!(info & KI_ENCDATA) || findgtk(k+K_DATA, dlen) < 0){
		fail("no GTK in 3/4");
		return;
	}
	memmove(sm.gtkrsc, k+K_RSC, 8);
	findigtk(k+K_DATA, dlen);
	sm.renew_snonce = 1;
	sm.installptk = (info & KI_INSTALL) != 0;
	sm.pending44 = 1;
	if(sendkey((info & KI_VER) | KI_PAIRWISE | KI_MIC | (info & KI_SECURE), k+K_REPLAY, nil, nil, 0) < 0){
		sm.pending44 = 0;
		fail("send 4/4");
		return;
	}
	wifi_osi_log("wpa: 3/4 -> 4/4");
}

static void
msg1of2(uchar *k, int info, int dlen)
{
	if(findgtk(k+K_DATA, dlen) < 0){
		wifi_osi_log("wpa: group 1/2 without GTK");
		return;
	}
	memmove(sm.gtkrsc, k+K_RSC, 8);
	installgtk();
	findigtk(k+K_DATA, dlen);
	sendkey((info & KI_VER) | KI_MIC | KI_SECURE, k+K_REPLAY, nil, nil, 0);
	wifi_osi_log("wpa: group 1/2 -> 2/2");
}

/* ---- entry points (from wpacb.S, called by the blob) ---------------- */

int
wpa_c_rx_eapol(uchar *src, uchar *buf, ulong len)
{
	uchar *k;
	int plen, info, dlen;

	USED(src);
	sm.nrx++;
	if(len < HDR + K_DATA || buf[1] != 3)
		return 0;
	plen = be16(buf+2);
	if(plen + HDR > len || plen < K_DATA)
		return 0;
	k = buf + HDR;
	if(k[K_TYPE] != 2)
		return 0;
	info = be16(k+K_INFO);
	/* 2: HMAC-SHA1 (PSK); 3: AES-CMAC (PSK-SHA256); 0: by the AKM (SAE) */
	if((info & KI_VER) != (sm.akm == KM_SAE ? 0 : sm.akm == KM_PSK_SHA256 ? 3 : 2)){
		wifi_osi_log("wpa: desc ver %d akm %#ux", info & KI_VER, sm.akm);
		return 0;
	}
	if(sm.replayset && memcmp(k+K_REPLAY, sm.replay, 8) <= 0)
		return 0;
	if(!(info & KI_ACK) || (info & KI_REQUEST))
		return 0;
	if(info & KI_MIC){
		if(checkmic(buf, HDR + plen) < 0){
			wifi_osi_log("wpa: bad MIC (wrong passphrase?)");
			return 0;
		}
		memmove(sm.replay, k+K_REPLAY, 8);
		sm.replayset = 1;
	}
	dlen = be16(k+K_DLEN);
	if(dlen > plen - K_DATA)
		return 0;
	if((info & KI_ENCDATA) && decryptdata(k, info, &dlen) < 0){
		wifi_osi_log("wpa: key data unwrap failed");
		return 0;
	}
	if(info & KI_PAIRWISE){
		if(info & KI_IDX)
			return 0;
		if(info & KI_MIC)
			msg3of4(k, info, dlen);
		else
			msg1of4(k, info);
	}else if(info & KI_MIC)
		msg1of2(k, info, dlen);
	return 0;
}

void
wpa_c_eapol_txcb(uchar *payload, ulong len, int txfail)
{
	USED(payload, len);
	if(!sm.pending44)
		return;
	if(txfail){
		wifi_osi_log("wpa: 4/4 tx failed");
		return;
	}
	sm.pending44 = 0;
	if(sm.installptk)
		installptk();
	sm.state = S_GROUP;
	installgtk();
	sm.state = S_DONE;
	blob((void*)esp_wifi_auth_done_internal, 0, 0, 0, 0, 0, 0);
	wifi_osi_log("wpa: 4-way handshake complete");
}

int
wpa_c_sta_init(void)
{
	memset(&sm, 0, sizeof sm);
	blob((void*)esp_wifi_register_eapol_txdonecb_internal, (ulong)wpacb_eapol_txcb, 0, 0, 0, 0, 0);
	return 1;
}

int
wpa_c_sta_connect(uchar *bssid)
{
	struct { int len; uchar ssid[32]; } *ssid;
	uchar *pmk;
	char *pass;
	int r;

	if(!(int)blob((void*)esp_wifi_sta_prof_is_rsn_internal, 0, 0, 0, 0, 0, 0)){
		if((int)blob((void*)esp_wifi_sta_get_prof_authmode_internal, 0, 0, 0, 0, 0, 0) != AUTH_OPEN)
			wifi_osi_log("wpa: profile is neither RSN nor open; connecting anyway");
		return (int)blob((void*)esp_wifi_sta_connect_internal, (ulong)bssid, 0, 0, 0, 0, 0);
	}
	sm.state = S_ASSOC;
	sm.replayset = 0;
	sm.renew_snonce = 1;
	sm.pending44 = 0;
	memmove(sm.bssid, bssid, 6);
	blob((void*)esp_wifi_get_macaddr_internal, 0, (ulong)sm.own, 0, 0, 0, 0);
	sm.pairwise = 1 << ((int)blob((void*)esp_wifi_sta_get_pairwise_cipher_internal, 0, 0, 0, 0, 0, 0) & 0xff);
	sm.group = 1 << ((int)blob((void*)esp_wifi_sta_get_group_cipher_internal, 0, 0, 0, 0, 0, 0) & 0xff);

	sm.pmf = (int)blob((void*)esp_wifi_sta_pmf_enabled, 0, 0, 0, 0, 0, 0) & 0xff;
	switch((int)blob((void*)esp_wifi_sta_get_prof_authmode_internal, 0, 0, 0, 0, 0, 0)){
	case AUTH_WPA3_PSK:
		sm.akm = KM_SAE;
		break;
	case AUTH_WPA2_PSK_SHA256:
		sm.akm = KM_PSK_SHA256;
		break;
	default:
		sm.akm = KM_PSK;
	}

	/* the IE goes first: the blob keeps the pointer (flag 1) and reads
	 * it when it builds the association request */
	memset(sm.ie, 0, sizeof sm.ie);
	sm.ielen = genrsnie(sm.ie+2);
	blob((void*)esp_wifi_set_appie_internal, APPIE_RSN, (ulong)sm.ie, sm.ielen, 1, 0, 0);
	{
		char hex[2*40+1];
		int i;

		for(i = 0; i < sm.ielen && i < 40; i++)
			snprint(hex+2*i, 3, "%.2ux", sm.ie[2+i]);
		wifi_osi_log("wpa: ie %s", hex);
	}

	/* PMK: computed once per profile, cached by the blob (IDF does the same) */
	ssid = blob((void*)esp_wifi_sta_get_prof_ssid_internal, 0, 0, 0, 0, 0, 0);
	pmk = (uchar*)blob((void*)esp_wifi_sta_get_ap_info_prof_pmk_internal, 0, 0, 0, 0, 0, 0);
	if((int)blob((void*)esp_wifi_sta_get_reset_nvs_pmk_internal, 0, 0, 0, 0, 0, 0) & 0xff){
		pass = (char*)blob((void*)esp_wifi_sta_get_prof_password_internal, 0, 0, 0, 0, 0, 0);
		if(strlen(pass) == 64)
			wifi_osi_log("wpa: 64-hex PSK not done yet; using it as a passphrase");
		wifi_osi_log("wpa: PBKDF2 for \"%.*s\" ...", ssid->len, (char*)ssid->ssid);
		pbkdf2_sha1(pass, ssid->ssid, ssid->len, pmk);
		blob((void*)esp_wifi_sta_update_ap_info_internal, 0, 0, 0, 0, 0, 0);
		blob((void*)esp_wifi_sta_set_reset_nvs_pmk_internal, 0, 0, 0, 0, 0, 0);
	}
	memmove(sm.pmk, pmk, PMKLEN);
	wifi_osi_log("wpa: connect %.2ux:%.2ux:%.2ux:%.2ux:%.2ux:%.2ux pairwise %#ux group %#ux pmf %d akm %#ux authmode %d",
		bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5], sm.pairwise, sm.group, sm.pmf, sm.akm,
		(int)blob((void*)esp_wifi_sta_get_prof_authmode_internal, 0, 0, 0, 0, 0, 0));
	r = (int)blob((void*)esp_wifi_sta_connect_internal, (ulong)bssid, 0, 0, 0, 0, 0);
	return r;
}

void
wpa_c_connected(uchar *bssid)
{
	wifi_osi_log("wpa: associated with %.2ux:%.2ux:%.2ux:%.2ux:%.2ux:%.2ux",
		bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
}

void
wpa_c_disconnected(int reason)
{
	wifi_osi_log("wpa: disconnected, reason %d (state %d)", reason & 0xff, sm.state);
	sm.state = S_IDLE;
	sm.pending44 = 0;
	memset(sm.kck, 0, sizeof sm.kck);
	memset(sm.tk, 0, sizeof sm.tk);
}

int
wpa_c_in_4way(void)
{
	return sm.state == S_4WAY1 || sm.state == S_4WAY3;
}

/* wifi_wpa_ie_t: proto, pairwise, group, key_mgmt, caps, num_pmkid,
 * pmkid, mgmt_group_cipher, rsnxe_capa */
int
wpa_c_parse_ie(uchar *ie, ulong len, int *data)
{
	Iedata d;
	int r;

	r = parseie(ie, len, &d);
	data[0] = d.proto;
	data[1] = cipher2pub(d.pairwise);
	data[2] = cipher2pub(d.group);
	data[3] = d.keymgmt;
	data[4] = d.caps;
	data[5] = 0;
	data[6] = 0;
	data[7] = cipher2pub(d.mgmtgroup);
	((uchar*)&data[8])[0] = d.rsnxe;
	return r;
}

void
wpa_report(void)
{
	print("wifi: wpa state %d rx %lud tx %lud keys %lud\n", sm.state, sm.nrx, sm.ntx, sm.ninstall);
}

/* ---- SAE (WPA3): wpa_funcs 18 and 19, as IDF's esp_wpa3.c --------- */

enum {
	SaeCommit	= 1,		/* SAE_MSG_COMMIT */
	SaeConfirm	= 2,
	StAntiClog	= 76,		/* WLAN_STATUS_ANTI_CLOGGING_TOKEN_REQ */
	StGroupUnsup	= 77,		/* WLAN_STATUS_FINITE_CYCLIC_GROUP_NOT_SUPPORTED */
	EDiscard	= 0x3000+27,	/* ESP_ERR_WIFI_DISCARD */
	Sidle = 0, Scommitted, Sconfirmed, Saccepted,
};

/* on the heap: .bss is full (the boot stack sits right above it) */
typedef struct Saest Saest;
struct Saest {
	Sae	s;
	int	state;
	uchar	msg[2+64+32+64];	/* group, token, scalar, element */
	uchar	tok[64];
	int	ntok;
};
static Saest *saep;
#define sae (*saep)

static void
stackroom(char *where)
{
	uchar here;

	if(up != nil && up->kstack != nil)
		wifi_osi_log("wpa: %s: stack %ld", where, (long)(&here - (uchar*)up->kstack));
}

uchar*
wpa_c_sae_build(uchar *bssid, ulong type, ulong *len)
{
	uchar own[6];
	char *pw;
	ulong t0;
	int n;

	*len = 0;
	if(saep == nil && (saep = mallocz(sizeof *saep, 1)) == nil)
		return nil;
	switch(type){
	case SaeCommit:
		stackroom("sae commit");
		t0 = clockus();
		pw = (char*)blob((void*)esp_wifi_sta_get_prof_password_internal, 0, 0, 0, 0, 0, 0);
		blob((void*)esp_wifi_get_macaddr_internal, 0, (ulong)own, 0, 0, 0, 0);
		memset(&sae.s, 0, sizeof sae.s);
		if(saepwe(&sae.s, own, bssid, (uchar*)pw, strlen(pw)) < 0 || saecommit(&sae.s, nil, nil) < 0){
			wifi_osi_log("wpa: sae no commit");
			return nil;
		}
		n = saewritecommit(&sae.s, sae.msg, sae.tok, sae.ntok);
		wifi_osi_log("wpa: sae commit %d tok %d %lud ms", n, sae.ntok, (clockus()-t0)/1000);
		sae.ntok = 0;
		sae.state = Scommitted;
		*len = n;
		return sae.msg;
	case SaeConfirm:
		if(sae.state != Scommitted)
			return nil;
		n = saewriteconfirm(&sae.s, sae.msg);
		sae.state = Sconfirmed;
		*len = n;
		return sae.msg;
	}
	return nil;
}

int
wpa_c_sae_parse(uchar *buf, ulong len, ulong type, ulong status)
{
	ulong t0;
	int r;

	status &= 0xffff;
	if(saep == nil)
		return -1;
	switch(type){
	case SaeCommit:
		if(sae.state != Scommitted)
			return EDiscard;
		if(status == StAntiClog){
			sae.ntok = len - 2;
			if(len < 2 || sae.ntok > sizeof sae.tok){
				sae.ntok = 0;
				return -1;
			}
			memmove(sae.tok, buf+2, sae.ntok);
			wifi_osi_log("wpa: sae token %d", sae.ntok);
			return 0;
		}
		stackroom("sae peer");
		t0 = clockus();
		r = saepeercommit(&sae.s, buf, len);
		if(r == SaeBadgroup){
			wifi_osi_log("wpa: sae group %d", len >= 2 ? buf[0]|buf[1]<<8 : -1);
			return StGroupUnsup;
		}
		if(r < 0){
			wifi_osi_log("wpa: sae bad commit %d st %lud", r, status);
			return -1;
		}
		wifi_osi_log("wpa: sae AP commit %lud ms", (clockus()-t0)/1000);
		return 0;
	case SaeConfirm:
		if(sae.state != Sconfirmed)
			return -1;
		r = saecheckconfirm(&sae.s, buf, len);
		if(r < 0){
			wifi_osi_log("wpa: sae bad confirm (password?)");
			memset(saep, 0, sizeof *saep);
			return -1;
		}
		memmove(sm.pmk, sae.s.pmk, PMKLEN);
		/* the association request that follows must say SAE (and
		 * MFPC|MFPR): rebuild the IE the blob will send */
		sm.akm = KM_SAE;
		sm.pmf = 1;
		sm.ielen = genrsnie(sm.ie+2);
		blob((void*)esp_wifi_set_appie_internal, APPIE_RSN, (ulong)sm.ie, sm.ielen, 1, 0, 0);
		sae.state = Saccepted;
		memset(&sae.s, 0, sizeof sae.s);
		wifi_osi_log("wpa: sae accepted");
		return 0;
	}
	return -1;
}

/* ---- self test (boot, before the radio): known answers ------------- */

static int
unhex(char *hex, uchar *out)
{
	int n, c, v;

	for(n = 0; hex[2*n] && hex[2*n+1]; n++){
		v = 0;
		for(c = 0; c < 2; c++){
			int x = hex[2*n+c];
			v <<= 4;
			v |= x >= 'a' ? x - 'a' + 10 : x >= 'A' ? x - 'A' + 10 : x - '0';
		}
		out[n] = v;
	}
	return n;
}

int
wpa_selftest(void)
{
	uchar k[32], in[64], out[64], want[64];
	int n, bad;

	bad = 0;
	/* IEEE 802.11i-2004 H.4.2: "password" / "IEEE" */
	pbkdf2_sha1("password", (uchar*)"IEEE", 4, out);
	unhex("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", want);
	if(memcmp(out, want, 32) != 0){
		bad |= 1;
		print("wpa: selftest PBKDF2 FAILED\n");
	}
	/* IEEE 802.11i-2004 H.3: PRF-192, key 0x0b x20, "prefix", "Hi There" */
	memset(k, 0x0b, 20);
	prf_sha1(k, 20, "prefix", (uchar*)"Hi There", 8, out, 24);
	unhex("bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606", want);
	if(memcmp(out, want, 24) != 0){
		bad |= 2;
		print("wpa: selftest PRF FAILED\n");
	}
	/* RFC 3394 4.1: 128-bit KEK, 128-bit key data */
	unhex("000102030405060708090A0B0C0D0E0F", k);
	n = unhex("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5", in);
	unhex("00112233445566778899AABBCCDDEEFF", want);
	if(aes_unwrap(k, in, n, out) < 0 || memcmp(out, want, 16) != 0){
		bad |= 4;
		print("wpa: selftest AES unwrap FAILED\n");
	}
	/* our IE parser on our own IE, and a WPA2-PSK beacon IE */
	{
		Iedata d;

		sm.group = CIPHER_CCMP;
		n = genrsnie(in);
		if(parseie(in, n, &d) < 0 || d.proto != PROTO_RSN || d.pairwise != CIPHER_CCMP
		|| d.group != CIPHER_CCMP || d.keymgmt != KM_PSK){
			bad |= 8;
			print("wpa: selftest RSN IE FAILED\n");
		}
		memset(&sm, 0, sizeof sm);
	}
	print("wpa: selftest %s\n", bad ? "FAILED" : "ok (PBKDF2, PRF, AES unwrap, RSN IE)");
	return bad;
}
