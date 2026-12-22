/*
 * The Plus's panel: board.c (supplies), epd.c (scan and process),
 * epdimg.c (images; compiled on the host too, by scripts/test-epdimg.sh).
 */
enum {
	Pw	= 1216,			/* panel, in scan order */
	Ph	= 684,
	Prow	= Pw/8,			/* bytes of a row, 1 bit a pixel */
	Lead	= 1,			/* idle clock before the data of a line */
	Lbytes	= Lead + Pw/4,		/* a line for the bus, 2 bits a pixel */
	Lines	= 688,			/* scanned: whole groups of 8 */
};

/* epdimg.c.  Bit planes: 1 is white, the first pixel is the high bit. */
void	epdwant(uchar*, uchar*, int, int, int, int*);
int	epddrive(uchar*, uchar*, uchar*);

/* keys.c */
enum { Khome, Kback, Knext, Kvolup, Kvoldown, Kpower, Nkey };
void	keysinit(void);
void	keyset(int, int);

/* light.c: brightness and warmth, 0 to 100 */
void	lightinit(void);
void	lightset(int, int);
void	lightget(int*, int*);
void	lighttoggle(void);

/* touch.c */
void	touchinit(void);

/* board.c */
int	touchreset(void);
int	xread(uchar*);			/* the expander's inputs, two ports */
int	epdpoweron(void);
void	epdpoweroff(void);

/* epd.c */
void	epdinit(void);
void	epddirty(int, int, int, int);

/* screen.c */
uchar*	screenfb(int*, int*, int*);
