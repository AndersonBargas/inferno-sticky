/*
 * Console on the machine's polled machputc()/machgetc().  A kproc drains
 * the input every tick into the keyboard queue.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

extern	void	(*consoleechoputs)(char*, int);
extern	void	(*consolelogputs)(char*, int);
extern	void	consoleecho(int);

void	(*screenputs)(char*, int);
int	uartquiet;			/* 1 = kernel text only in /dev/log */
int	kprintmute;			/* klog.c's deferred console */
static Lock	outlock;

void
uartputc(int c)
{
	machputc(c);
	machflush();
}

void
uartputs(char *s, int n)
{
	int lk;

	lk = canlock(&outlock);
	while(n-- > 0){
		if(*s == '\n')
			machputc('\r');
		machputc(*s++);
	}
	machflush();
	if(lk)
		unlock(&outlock);
}

static void
consputs(char *s, int n)
{
	if(!uartquiet && !kprintmute)
		uartputs(s, n);
}

void
setpanic(void)
{
	uartquiet = 0;
	kprintmute = 0;
}

void
uartinstall(void)
{
	screenputs = consputs;
	consoleechoputs = uartputs;
	consolelogputs = klogputs;
	if(kbdq == nil)
		kbdq = qopen(2*1024, 0, nil, nil);
	qnoblock(kbdq, 1);
}

/* ^P on the console: a machine with a screen sends a copy of it */
__attribute__((weak)) void
fbdump(void)
{
	print("no display\n");
}

void
uartkproc(void *a)
{
	int c, full;

	USED(a);
	full = 0;
	while(waserror())	/* no memory for a key, say; the console goes on */
		iprint("uart: %s\n", up->env->errstr);
	for(;;){
		while((c = machgetc()) >= 0){
			if(c == 'P'-'@'){
				fbdump();
				continue;
			}
			if(c == '\r')
				c = '\n';
			if(qlen(kbdq) == 0)
				full = 0;
			/* never wait for whoever reads the keyboard */
			if(!qputbyte(kbdq, c)){
				if(!full)
					print("uart: nobody reads the keyboard: keys dropped\n");
				full = 1;
				continue;
			}
			consoleecho(c);
		}
		tsleep(&up->sleep, return0, nil, 10);
	}
}
