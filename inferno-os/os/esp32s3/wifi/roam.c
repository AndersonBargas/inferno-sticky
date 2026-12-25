/*
 * When the station changes access points, and to which.
 *
 * A mesh (or any network of several access points) has one name on many
 * BSSIDs, and the choice is the station's.  The blob picks the strongest
 * when it joins and then holds on to it until its beacons are gone, so a
 * device that was carried to another room stays on the far access point.
 *
 * Only decisions here, no radio: wifi.c (wifikeep) reads the RSSI, scans
 * and joins.  scripts/test-roam.sh runs this file on the host.
 */
#include "u.h"
#include "../port/lib.h"
#include "roam.h"

/* a new association, by a roam or not; the backoff survives it */
void
roamjoined(Roam *r)
{
	if(r->backoff < RoamMin)
		r->backoff = RoamMin;
	r->avg = 0;
	r->scanavg = 0;
	r->wait = r->backoff;
}

/* a reading, every RoamPoll seconds; 1: scan now for a better AP */
int
roampoll(Roam *r, int rssi)
{
	if(rssi >= 0 || rssi < -127)
		return 0;		/* no reading */
	if(r->avg == 0)
		r->avg = rssi;
	else
		r->avg = (3*r->avg + rssi - 2)/4;	/* rounded; both are negative */
	if(r->wait > 0)
		r->wait--;
	if(r->avg > RoamLow){
		r->backoff = RoamMin;
		if(r->wait > RoamMin)
			r->wait = RoamMin;
		r->scanavg = 0;
		return 0;
	}
	/* on the move: what the last scan saw is old */
	if(r->scanavg != 0 && r->avg <= r->scanavg - RoamDrop){
		r->backoff = RoamMin;
		r->scanavg = 0;
		if(r->wait > 1)
			r->wait = 1;
	}
	return r->wait == 0;
}

/* how the scan that roampoll asked for ended: 1: we moved to a better AP */
void
roamresult(Roam *r, int moved)
{
	if(moved){
		r->backoff = RoamMin;
		r->wait = RoamMin;
		return;
	}
	r->scanavg = r->avg;
	r->wait = r->backoff;
	r->backoff *= 2;
	if(r->backoff > RoamMax)
		r->backoff = RoamMax;
}

/*
 * The strongest AP of the network, other than cur, with an RSSI of at
 * least min; -1 if there is none.  Its security has to be one the join
 * can use: an open network of the same name is another network.
 */
int
roampick(uchar *rec, int n, char *ssid, int open, int wpa3, uchar *cur, int min)
{
	int i, best, rssi, bestrssi, auth;

	best = -1;
	bestrssi = min - 1;
	for(i = 0; i < n; i++, rec += APRECSZ){
		if(strncmp((char*)rec+AP_SSID, ssid, 32) != 0)
			continue;
		if(memcmp(rec+AP_BSSID, cur, 6) == 0)
			continue;
		auth = rec[AP_AUTH];
		if(open){
			if(auth != 0)
				continue;
		}else if(wpa3){
			if(auth != 6 && auth != 7)	/* WPA3, WPA2/WPA3 */
				continue;
		}else if(auth != 3 && auth != 4 && auth != 7)	/* WPA2, WPA/WPA2, WPA2/WPA3 */
			continue;
		rssi = (signed char)rec[AP_RSSI];
		if(rssi > bestrssi){
			best = i;
			bestrssi = rssi;
		}
	}
	return best;
}
