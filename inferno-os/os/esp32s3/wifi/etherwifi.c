/*
 * The WiFi station as an Inferno network card (#l, type "wifi").
 *
 * The blob does the 802.11 side: once the station is associated (and
 * wpa.c has installed the keys), it hands every received data frame to
 * the rx callback as an Ethernet II frame, and esp_wifi_internal_tx()
 * takes an Ethernet II frame and sends it.  So this driver only moves
 * Blocks: no descriptors, no interrupts of its own.
 *
 *  - rx: the blob calls etherwifi_rx() (windowed, through the trampoline
 *    in wpacb.S) from its own task, a kproc here.  The frame is copied
 *    into a Block, given to etheriq(), and the blob's buffer is released
 *    with esp_wifi_internal_free_rx_buffer().
 *  - tx: transmit() drains the output queue straight into
 *    esp_wifi_internal_tx(), which copies the frame.  A qlock keeps two
 *    writers from interleaving.
 *
 * The callback is registered by wifi.c once the station is connected
 * (the same moment IDF's netif glue does it).  Frames sent before that
 * are dropped and counted, which is what a card with no carrier does.
 *
 * Multicast: the station gets every group frame the AP forwards (the
 * blob has no group filter in STA mode), so joining a group needs no
 * hardware change; the count is kept for ifstat only.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "../port/netif.h"
#include "../etherif.h"

extern ulong	wifi_callw(void *fn, ulong *args);
extern int	esp_wifi_get_macaddr_internal(int, uchar*);
extern int	esp_wifi_internal_tx(int, void*, int);
extern void	esp_wifi_internal_free_rx_buffer(void*);
extern int	esp_wifi_internal_reg_rxcb(int, void*);
extern void	wpacb_wifi_rx(void);		/* windowed entry, wpacb.S */
extern int	wifi_inited;			/* wifi.c */
extern int	nopreempt;			/* port/taslock.c */

enum {
	IfSta	= 0,		/* WIFI_IF_STA */
	Maxframe = 1514,
};

typedef struct Ctlr Ctlr;
struct Ctlr {
	QLock	txl;
	int	up;		/* rx callback registered (associated) */
	ulong	ntx, nrx, txerr, txdown, rxdrop;
	int	lasterr;
	int	nmulti;
};

static Ctlr	wctlr;
static int	registered;	/* the blob has our rx callback */
static Ether	*wether;

static ulong
blob(void *fn, ulong a0, ulong a1, ulong a2)
{
	ulong a[13];

	memset(a, 0, sizeof a);
	a[0] = a0; a[1] = a1; a[2] = a2;
	return wifi_callw(fn, a);
}

/* called by the blob, from its rx task, for each data frame */
int
etherwifi_rx(void *buf, ushort len, void *eb)
{
	Ether *e;
	Block *b;

	/*
	 * etheriq() wakes the reader of the conversation; that must not
	 * switch processes here, under the blob's windowed frames (see
	 * nopreempt in port/taslock.c)
	 */
	nopreempt++;
	e = wether;
	if(e != nil && buf != nil && len >= ETHERHDRSIZE && len <= Maxframe){
		b = iallocb(len);
		if(b != nil){
			memmove(b->wp, buf, len);
			b->wp += len;
			etheriq(e, b, 1);
			wctlr.nrx++;
		}else
			wctlr.rxdrop++;
	}else
		wctlr.rxdrop++;
	nopreempt--;
	if(eb != nil)
		blob((void*)esp_wifi_internal_free_rx_buffer, (ulong)eb, 0, 0);
	return 0;
}

/* wifi.c, once STA_CONNECTED has arrived */
void
etherwifi_up(void)
{
	int r;

	r = (int)blob((void*)esp_wifi_internal_reg_rxcb, IfSta, (ulong)wpacb_wifi_rx, 0);
	print("wifi: ether: rx callback -> 0x%ux\n", (uint)r);
	if(r == 0)
		registered = wctlr.up = 1;
	if(wether != nil)
		wether->link = wctlr.up;
}

/*
 * osi.c, on STA_CONNECTED/STA_DISCONNECTED.  The registration survives a
 * reconnect, so only the carrier flag changes here.
 */
void
etherwifi_link(int on)
{
	wctlr.up = on && registered;
	if(wether != nil)
		wether->link = wctlr.up;	/* "link" in /net/ether0/stats */
}

int
etherwifi_islink(void)
{
	return wctlr.up;
}

static void
wtransmit(Ether *e)
{
	Block *b;
	int r, len;

	qlock(&wctlr.txl);
	while((b = qget(e->oq)) != nil){
		len = BLEN(b);
		if(!wctlr.up)
			wctlr.txdown++;
		else if(len < ETHERHDRSIZE || len > Maxframe)
			wctlr.txerr++;
		else{
			r = (int)blob((void*)esp_wifi_internal_tx, IfSta, (ulong)b->rp, len);
			if(r != 0){
				wctlr.txerr++;
				wctlr.lasterr = r;
			}else
				wctlr.ntx++;
		}
		freeb(b);
	}
	qunlock(&wctlr.txl);
}

static void
wattach(Ether *e)
{
	USED(e);
}

extern long	wifi_ctl(char*);		/* wifi.c */
extern char*	wifi_status(char*, char*, int);

static long
wifstat(Ether *e, void *a, long n, ulong off)
{
	enum { Nbuf = 320 + 16*80 };
	char *buf, *p;
	long r;

	USED(e);
	buf = smalloc(Nbuf);
	if(waserror()){
		free(buf);
		nexterror();
	}
	p = seprint(buf, buf+Nbuf,
		"link %d tx %lud rx %lud txerr %lud (last 0x%ux) txdown %lud rxdrop %lud multi %d\n",
		wctlr.up, wctlr.ntx, wctlr.nrx, wctlr.txerr, (uint)wctlr.lasterr,
		wctlr.txdown, wctlr.rxdrop, wctlr.nmulti);
	wifi_status(p, buf+Nbuf, wctlr.up);
	r = readstr(off, a, n, buf);
	poperror();
	free(buf);
	return r;
}

/* scan, essid, key, wpa3, join, leave, roam, sleep (see wifi_ctl in wifi.c) */
static long
wctl(Ether *e, void *a, long n)
{
	char cmd[160];
	int i;

	USED(e);
	if(n >= sizeof cmd)
		error(Ebadctl);
	memmove(cmd, a, n);
	cmd[n] = 0;
	for(i = n-1; i >= 0 && (cmd[i] == '\n' || cmd[i] == ' '); i--)
		cmd[i] = 0;
	if(waserror()){
		memset(cmd, 0, sizeof cmd);	/* a key may be in it */
		nexterror();
	}
	wifi_ctl(cmd);
	poperror();
	memset(cmd, 0, sizeof cmd);
	return n;
}

static void
wmulticast(void *arg, uchar *addr, int on)
{
	USED(arg, addr);
	if(on)
		wctlr.nmulti++;
	else if(wctlr.nmulti > 0)
		wctlr.nmulti--;
}

static int
wreset(Ether *e)
{
	uchar mac[Eaddrlen];

	if(!wifi_inited)
		return -1;
	memset(mac, 0, sizeof mac);
	if(blob((void*)esp_wifi_get_macaddr_internal, IfSta, (ulong)mac, 0) != 0 ||
	   (mac[0]|mac[1]|mac[2]|mac[3]|mac[4]|mac[5]) == 0)
		return -1;	/* the blob is not up */
	memmove(e->ea, mac, Eaddrlen);
	e->ctlr = &wctlr;
	e->mbps = 54;
	e->attach = wattach;
	e->transmit = wtransmit;
	e->ifstat = wifstat;
	e->ctl = wctl;
	e->arg = e;
	e->multicast = wmulticast;
	wether = e;
	return 0;
}

void
etherwifilink(void)
{
	addethercard("wifi", wreset);
}
