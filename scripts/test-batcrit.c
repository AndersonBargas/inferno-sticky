/*
 * reterminal-sticky/batcrit.c on the host: when the Sticky powers off by
 * itself.  Run by test-bus.sh.
 */
#include "test-bus.h"
extern char *getenv(const char*);
#include "batcrit-host.c"

static int fails;

typedef struct R { int discharging, mv, pct; } R;

/* the reading (from 1) at which it is critical, 0 if never */
static int
when(int limit, R *r, int nr)
{
	int i, n;

	n = 0;
	for(i = 0; i < nr; i++)
		if(batcritical(&n, limit, r[i].discharging, r[i].mv, r[i].pct))
			return i+1;
	return 0;
}

#define T(what, limit, want, ...) do{ \
	R r[] = {__VA_ARGS__}; \
	int got = when(limit, r, nelem(r)); \
	if(got != want){ \
		printf("test-batcrit: FAIL %s: at reading %d, not %d\n", what, got, want); \
		fails++; \
	}else if(getenv("V")) \
		printf("test-batcrit: ok   %s\n", what); \
}while(0)

int
main(void)
{
	T("a cell that is empty", 3200, 3, {1,3190,4}, {1,3180,3}, {1,3170,3});
	T("the limit itself counts", 3200, 3, {1,3200,9}, {1,3200,9}, {1,3200,9});
	T("a dip under load", 3200, 0, {1,3150,40}, {1,3150,40}, {1,3600,40}, {1,3150,40}, {1,3150,40});
	T("a dip, and then empty", 3200, 5, {1,3150,5}, {1,3300,5}, {1,3190,4}, {1,3190,4}, {1,3190,4});
	T("the charger arrives in time", 3200, 0, {1,3100,1}, {1,3100,1}, {0,3100,1}, {0,3150,1});
	T("low, and charging", 3200, 0, {0,3000,0}, {0,3000,0}, {0,3000,0}, {0,3000,0});
	T("a gauge that says 0% with the cell full", 3200, 0, {1,4000,0}, {1,4000,0}, {1,4000,0}, {1,4000,0});
	T("0%, and the voltage agrees", 3200, 3, {1,3380,0}, {1,3380,1}, {1,3380,0});
	T("2% is not empty", 3200, 0, {1,3380,2}, {1,3380,2}, {1,3380,2}, {1,3380,2});
	T("a gauge that says 50% with the cell empty", 3200, 3, {1,3100,50}, {1,3100,50}, {1,3100,50});
	T("turned off", 0, 0, {1,2900,0}, {1,2900,0}, {1,2900,0}, {1,2900,0});
	printf("test-batcrit: %s\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
