/*
 * What a driver of the Sticky takes from the kernel, for the host tests of
 * the I2C bus, the touch panel (test-i2c.c) and the microSD (test-sd.c).
 * Every GPIO access goes to the model of the test; the clock only moves
 * when the driver waits.  See test-bus.sh.
 */
#pragma once
#define _DEFAULT_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#define ulong	unsigned int		/* 32 bits, as on the board */
typedef unsigned char uchar;
typedef long long vlong;
typedef unsigned long long uvlong;
typedef struct Rendez { int x; } Rendez;
typedef struct QLock { int held; } QLock;
typedef struct Proc { Rendez sleep; } Proc;
typedef struct Mach { ulong ticks; } Mach;

#define nil	((void*)0)
#define USED(...)	((void)0)
#define nelem(x)	((int)(sizeof(x)/sizeof((x)[0])))
#define HZ		100
#define TK2MS(t)	((t)*(1000/HZ))
#define MACHP(n)	(hostmach())
#define up		(&hostproc)

extern Proc	hostproc;
extern uvlong	now;			/* us */
Mach	*hostmach(void);

/* the pins, in the model of each test */
void	gpiow(int reg, ulong v);
ulong	gpior(int reg);
extern ulong	hostmux[64];

void	*malloc(unsigned long);
void	*memset(void*, int, unsigned long);
void	*memmove(void*, const void*, unsigned long);
int	memcmp(const void*, const void*, unsigned long);
int	strcmp(const char*, const char*);
int	strncmp(const char*, const char*, unsigned long);
int	printf(const char*, ...);
char	*getenv(const char*);
#define long	int			/* so that (long)(a - b) < 0 works */

void	print(char*, ...);
char	*seprint(char*, char*, char*, ...);
int	snprint(char*, int, char*, ...);
void	microdelay(int);
void	delay(int);
void	sched(void);
int	return0(void*);
void	sleep(Rendez*, int(*)(void*), void*);
void	tsleep(Rendez*, int(*)(void*), void*, int);
int	wakeup(Rendez*);
void	qlock(QLock*);
void	qunlock(QLock*);

/* errors */
extern jmp_buf	errs[32];
extern int	nerrs;
extern char	*errstr;
#define waserror()	setjmp(errs[nerrs++])
#define poperror()	(nerrs--)
void	nexterror(void);
void	error(char*);

extern int	scrscale;		/* screen.c */
void	mousetrack(int, int, int, int);
ulong	beatnowus(void);
void	beattouch(int);
void	timeoutlog(char*, ulong, int);

/* i2c.c */
enum { I2CSENS, I2CTOUCH, Ni2cbus };
enum { I2COK = 0, I2CERR = -1, I2CTMO = -2, I2CDATA = -3 };
void	i2cpinconf(int, int, int);
void	i2cpinset(int, int);
int	i2cpinread(int);
int	i2cinit(void);
int	i2cprobe(int, int);
int	i2cread(int, int, int, int, void*, int);
int	i2cwrite(int, int, int, int, void*, int);
void	i2crevive(int);
void	i2cslow(int, int);
void	i2cbusreset(int);
int	i2cdead(int, int);
char	*i2cstatstr(char*, int);
char	*i2cscanstr(void);
void	i2cscan(void);

#include "board.h"
