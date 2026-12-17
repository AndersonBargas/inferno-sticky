/* SAE (WPA3-Personal), group 19: sae.c */
enum {
	SaeGroup	= 19,

	SaeBadlen	= -1,
	SaeBadgroup	= -2,
	SaeBadscalar	= -3,
	SaeBadelem	= -4,
	SaeReflect	= -5,
	SaeBadconfirm	= -6,
};

typedef struct Sae Sae;
struct Sae {
	ECpoint	pwe;
	uchar	rand[32];
	uchar	mask[32];
	uchar	scalar[32];	/* own commit */
	ECpoint	elem;
	uchar	pscalar[32];	/* the AP's commit */
	ECpoint	pelem;
	uchar	kck[32];
	uchar	pmk[32];
	uchar	pmkid[16];
	int	sc;		/* send-confirm */
};

int	saepwe(Sae*, uchar*, uchar*, uchar*, int);
int	saecommit(Sae*, uchar*, uchar*);
int	saewritecommit(Sae*, uchar*, uchar*, int);
int	saepeercommit(Sae*, uchar*, int);
int	saewriteconfirm(Sae*, uchar*);
int	saecheckconfirm(Sae*, uchar*, int);
void	kdfsha256(uchar*, int, uchar*, int, char*, uchar*, int);
