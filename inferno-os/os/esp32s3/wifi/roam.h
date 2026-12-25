/*
 * wifi_ap_record_t (IDF 5.5): bssid[6] at +0, ssid[33] at +6, primary at
 * +39, rssi (int8) at +44, authmode at +48.  The blob writes the array
 * with its own stride, sizeof(wifi_ap_record_t) = 92 (round 20 read
 * record 1 at 128 and got an empty one).
 */
enum {
	APRECSZ		= 92,
	AP_BSSID	= 0,
	AP_SSID		= 6,
	AP_CHAN		= 39,
	AP_RSSI		= 44,
	AP_AUTH		= 48,

	RoamPoll	= 5,	/* s between two readings of the RSSI */
	RoamLow		= -70,	/* dBm: below this, look for a better AP */
	RoamGain	= 8,	/* dB: what a better AP must have more */
	RoamDrop	= 6,	/* dB lost since the last scan: scan again soon */
	RoamMin		= 6,	/* polls: the first scan, 30 s after a join */
	RoamMax		= 120,	/* polls: 10 min, when the scans find nothing */
};

typedef struct Roam Roam;
struct Roam {
	int	avg;		/* RSSI, averaged; 0: no reading yet */
	int	wait;		/* polls until a scan is allowed */
	int	backoff;	/* the wait after the next scan in vain */
	int	scanavg;	/* avg at the last scan; 0: none */
};

extern void	roamjoined(Roam*);
extern int	roampoll(Roam*, int);
extern void	roamresult(Roam*, int);
extern int	roampick(uchar*, int, char*, int, int, uchar*, int);
