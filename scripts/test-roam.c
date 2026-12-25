/*
 * os/esp32s3/wifi/roam.c on the host; see test-roam.sh.
 */
#include <stdio.h>
#include <string.h>

typedef unsigned char uchar;
#include "roam.h"
#include "roam-host.c"

static int bad;

static void
check(int ok, char *what)
{
	if(!ok){
		printf("test-roam: FAIL %s\n", what);
		bad = 1;
	}
}

static uchar recs[8*APRECSZ];
static int nrec;

static void
ap(int id, char *ssid, int rssi, int auth)
{
	uchar *r = recs + nrec++*APRECSZ;

	memset(r, 0, APRECSZ);
	r[AP_BSSID+5] = id;
	strcpy((char*)r+AP_SSID, ssid);
	r[AP_RSSI] = rssi;
	r[AP_AUTH] = auth;
}

/* polls until a scan is asked for, at a steady rssi; -1: none in max */
static int
until(Roam *r, int rssi, int max)
{
	int i;

	for(i = 1; i <= max; i++)
		if(roampoll(r, rssi))
			return i;
	return -1;
}

int
main(void)
{
	Roam r;
	uchar cur[6] = { 0, 0, 0, 0, 0, 1 };
	int i, n, last;

	/* a good signal never scans, a missing reading neither */
	memset(&r, 0, sizeof r);
	roamjoined(&r);
	check(until(&r, -60, 10000) < 0, "scan with a good signal");
	check(until(&r, 0, 1000) < 0, "scan with no reading");

	/* one bad reading is not a weak signal */
	check(!roampoll(&r, -85), "scan after one bad reading");
	check(until(&r, -60, 100) < 0, "scan after the signal came back");

	/* a weak one scans, not before 30 s after the join */
	memset(&r, 0, sizeof r);
	roamjoined(&r);
	check(until(&r, -78, 100) == RoamMin, "first scan 30 s after the join");

	/* nothing better: each wait is longer, up to RoamMax */
	last = 0;
	for(i = 0; i < 8; i++){
		roamresult(&r, 0);
		n = until(&r, -78, 1000);
		check(n >= last && n <= RoamMax, "waits grow up to the limit");
		last = n;
	}
	check(last == RoamMax, "the longest wait is reached");

	/* carried away from there: soon again */
	roamresult(&r, 0);
	n = until(&r, -88, 1000);
	check(n > 0 && n <= RoamMin, "a falling signal scans soon");

	/* a roam that failed keeps its wait through the rejoin */
	memset(&r, 0, sizeof r);
	roamjoined(&r);
	for(i = 0; i < 4; i++){
		until(&r, -78, 1000);
		roamresult(&r, 0);
		roamjoined(&r);
	}
	check(until(&r, -78, 1000) > 4*RoamMin, "failed roams back off");

	/* the choice */
	nrec = 0;
	ap(1, "Casa", -75, 7);		/* where we are */
	ap(2, "Casa", -50, 7);
	ap(3, "Casa", -45, 0);		/* open: not our network */
	ap(4, "Casa", -44, 6);		/* WPA3 only */
	ap(5, "Casa_IoT", -40, 3);
	ap(6, "Casa", -60, 3);
	check(roampick(recs, nrec, "Casa", 0, 0, cur, -67) == 1, "the strongest WPA2");
	check(roampick(recs, nrec, "Casa", 0, 1, cur, -67) == 3, "the strongest WPA3");
	check(roampick(recs, nrec, "Casa", 1, 0, cur, -67) == 2, "the open one");
	check(roampick(recs, nrec, "Casa", 0, 0, cur, -49) == -1, "none strong enough");
	check(roampick(recs, 1, "Casa", 0, 0, cur, -127) == -1, "not the one we are on");
	check(roampick(recs, 0, "Casa", 0, 0, cur, -127) == -1, "an empty scan");

	if(!bad)
		printf("test-roam: ok\n");
	return bad;
}
