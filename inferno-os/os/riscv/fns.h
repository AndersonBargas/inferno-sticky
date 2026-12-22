#include "../port/portfns.h"

/*
 * What a machine (os/qemu-rv32, os/esp32s31) provides in machine.c.
 */
void	machearly(void);		/* first thing in main(): watchdogs */
void	machinit(void);			/* with the console up */
void	machputc(int);			/* console out, polled */
void	machflush(void);		/* end of a burst of machputc */
int	machgetc(void);			/* console in, -1 if nothing */
uvlong	machus(void);			/* monotonic microseconds */
void	machtimerinit(void);		/* HZ interrupts, still masked */
int	machintr(ulong);		/* mcause: MIclock, MIother or MInone */
void	machreboot(void);
void	machmem(Conf*);			/* fill in the two memory banks */
ulong	machrandom(void);		/* a raw random word, if there is one */
void*	machrootfs(ulong*);		/* memory-mapped RFS1 image, or nil */
extern	char	machname[];

enum {
	MInone,				/* not known: spurious */
	MIclock,			/* the HZ tick, already acknowledged */
	MIother,			/* handled by the machine */
};

/* l.S */
void	kproctramp(void);
void	trapdrop(void);
/* main.c */
void	kprocreturn(void*);
char*	kernversion(void);
/* trap.c */
void	trap(Ureg*);
extern	ulong	intrspurious;
/* conf.c */
void	links(void);
/* clock.c */
void	clockinit(void);
void	clocktick(Ureg*);
void	clockcheck(void);
void	delay(int);
uvlong	perfnowus(void);
void	cpuin(Proc*);
void	cpuout(Proc*);
void	idlehands(void);
extern	uvlong	cpuidleus;
/* console.c */
void	uartinstall(void);
void	uartkproc(void*);
void	uartputs(char*, int);
void	uartputc(int);
extern	void	(*screenputs)(char*, int);
extern	int	uartquiet;
extern	int	kprintmute;
extern	int	consoleprint;

/* shared with the ESP32-S3 port: ../esp32s3/{rootsel,ramfs,klog}.c */
void	rootfsinit(void);
extern	int	rootfsfull;
int	flashinit(void);
int	flashread(ulong, void*, ulong);
void*	flashat(ulong);
extern	ulong	flashrootoff, flashrootlen;
int	flashrgnread(ulong, ulong, ulong, void*, ulong);
int	flashrgnprog(ulong, ulong, ulong, void*, ulong);
int	flashrgnerase(ulong, ulong, ulong, ulong);
extern	int	flashwrok;
extern	ulong	flashwrbase, flashwrlen;
void	ramfsinit(void);
void	datafsinit(void);
void	klogputs(char*, int);
long	klogread(Chan*, void*, long, vlong);
long	klogwrite(void*, long);
void	klogclear(void);
ulong	klogstart(void);
void	klogconsole(int);
int	klogstat(char*, int);
void	xbankfree(ulong*, ulong*);
char*	procstat(char*, char*);

#define	waserror()	(up->nerrlab++, setlabel(&up->errlab[up->nerrlab-1]))
#define	getcallerpc(x)	((ulong)__builtin_return_address(0))
#define	coherence()	/* one hart: it sees its own stores in order */
#define	cycles()	(0)
#define	procrestore(p)	USED(p)
#define	procsave(p)	USED(p)
