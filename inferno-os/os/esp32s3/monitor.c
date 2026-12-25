/*
 * Emergency monitor on the console's UART (docs/monitor.md): what the
 * kernel is doing when nothing else answers.
 *
 * uart.c opens it from the receive interrupt, so it needs interrupts and
 * nothing more: no scheduler, no Dis VM, no Tk, no file system.  It runs
 * with interrupts off, on the stack of the exceptions, which nobody else
 * uses while the kernel lives.  The code that was interrupted may hold any
 * lock, so nothing here locks, allocates or calls print: it reads the
 * tables and writes to the UART.  A pointer is checked before it is
 * followed, because the monitor is for a kernel that may be broken; an
 * exception in here is a crash as any other (record and reset).
 *
 * It only reads.  There is no command to write memory, nor to show it: what
 * comes out are registers and code addresses, as in /dev/crashlog.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

enum {
	Idlems		= 60000,	/* nobody types: go on */
	Ntrace		= 48,		/* code addresses of a stack */
};

extern QLock	disvm;			/* port/dis.c */
extern char	*statename[];		/* port/proc.c */
extern int	uartraw;
extern int	stackbroken(ulong*);		/* port/proc.c */
extern char*	poolsizes(int, ulong*, ulong*, ulong*);	/* port/alloc.c */
extern char	_exc_stack_top[], _stack_top[];
extern void	sleep_onstack(void (*fn)(void*), void *arg, void *top);	/* l.s */

/* ---- output: no print, no lock ---- */

static void
puts0(char *s)
{
	for(; *s != 0; s++){
		if(*s == '\n'){
			uartputc('\r');
			wdtfeed();
		}
		uartputc(*s);
	}
}

/* v in decimal, at least w wide */
static void
putd(ulong v, int w)
{
	char b[24], *p;

	p = b + sizeof b;
	*--p = 0;
	do{
		*--p = '0' + v%10;
		v /= 10;
		w--;
	}while(v != 0);
	for(; w > 0 && p > b; w--)
		*--p = ' ';
	puts0(p);
}

static void
putx(ulong v)
{
	puts0("0x");
	intrhexputs(v);
}

/* at most n characters of a name that may be garbage, filled up to n */
static void
putname(char *s, int n)
{
	char b[2];

	b[1] = 0;
	for(; n > 0 && *s != 0; n--, s++){
		b[0] = *s < ' ' || *s >= 0x7F ? '.' : *s;
		puts0(b);
	}
	while(n-- > 0)
		puts0(" ");
}

static void
putkv(char *k, ulong v)
{
	puts0(k);
	putd(v, 0);
}

/* ---- the kernel's tables ---- */

/* may n bytes at p be read?  Only the memories the kernel keeps data in */
static int
readable(void *p, ulong n)
{
	ulong a;

	a = (ulong)p;
	if(a & 3)
		return 0;
	if(a >= DRAM_BASE && a < DRAM_TOP)
		return n <= DRAM_TOP - a;
	if(psramok && a >= PSRAM_MAP_BASE && a < PSRAM_MAP_BASE + PSRAM_MAP_SIZE)
		return n <= PSRAM_MAP_BASE + PSRAM_MAP_SIZE - a;
	return 0;
}

static Proc*
findproc(ulong pid)
{
	Proc *p;
	int i;

	for(i = 0; i < conf.nproc; i++){
		p = proctab(i);
		if(p->state != Dead && p->pid == pid)
			return p;
	}
	return nil;
}

static int
waits(Proc *p)
{
	return p->state == Queueing && readable(p->qlock, sizeof(QLock));
}

static void
procs(void)
{
	Proc *p;
	int i;

	puts0("    pid name           state     pri   cpu ms  stack free\n");
	for(i = 0; i < conf.nproc; i++){
		p = proctab(i);
		if(p->state == Dead)
			continue;
		puts0(p == up ? "* " : "  ");
		putd(p->pid, 5);
		puts0(" ");
		putname(p->text, 14);
		puts0(" ");
		putname((uint)p->state <= Rendezvous ? statename[p->state] : "?", 8);
		putd(p->pri, 5);
		putd((ulong)(p->cpuus/1000), 9);
		if(readable(p->kstack, KSTACK)){
			putd(stackfree(p), 12);
			if(stackbroken((ulong*)p->kstack))
				puts0(" OVERFLOW");
		}else
			puts0("           ?");
		puts0("\n");
	}
	if(up == nil)
		puts0("no process had the CPU\n");
}

/* as /dev/lockstat (port/lockstat.c), with no copy of the table */
static void
locks(void)
{
	Proc *p, *o;
	int i, n, any;

	any = 0;
	for(i = 0; i < conf.nproc; i++){
		p = proctab(i);
		if(!waits(p))
			continue;
		any = 1;
		putd(p->pid, 5);
		puts0(" ");
		putname(p->text, 14);
		puts0(" waits ");
		putd(TK2MS(m->ticks - p->qsince), 0);
		puts0(" ms at ");
		putx(p->qpc);
		if(p->qlock == &disvm)
			puts0(" for the Dis VM");
		else{
			puts0(" for lock ");
			putx((ulong)p->qlock);
		}
		if(p->qlock->qowner == 0){
			puts0(", holder unknown\n");
			continue;
		}
		putkv(", taken by ", p->qlock->qowner);
		puts0(" at ");
		putx(p->qlock->qownerpc);
		o = findproc(p->qlock->qowner);
		if(o == nil)
			puts0(": ENDED");
		for(n = 0; o != nil && o != p && waits(o) && n < conf.nproc; n++)
			o = findproc(o->qlock->qowner);
		if(o == p)
			puts0(": DEADLOCK");
		puts0("\n");
	}
	if(!any)
		puts0("no process waits for a lock\n");
}

static void
memory(void)
{
	ulong su, st, pu, pt, cur, arena, max;
	char *name;
	int i;

	memstat(&su, &st, &pu, &pt);
	putkv("sram  ", su);
	putkv(" of ", st);
	putkv(" bytes used\npsram ", pu);
	putkv(" of ", pt);
	puts0(" bytes used\npool         in use       taken         limit\n");
	for(i = 0; (name = poolsizes(i, &cur, &arena, &max)) != nil; i++){
		putname(name, 8);
		putd(cur, 11);
		putd(arena, 12);
		putd(max, 14);
		puts0("\n");
	}
}

/* every word from sp to top that may be a return address */
static void
trace(ulong sp, ulong top)
{
	ulong *s;
	int n;

	n = 0;
	for(s = (ulong*)(sp & ~3UL); (ulong)s < top && n < Ntrace; s++)
		if(iscode(*s)){
			puts0(n%6 == 0 ? n == 0 ? "stack: " : "\n       " : " ");
			putx(*s);
			n++;
		}
	puts0(n == 0 ? "stack: no code address\n" : "\n");
}

static int
onstack(Proc *p, ulong sp)
{
	return readable(p->kstack, KSTACK) &&
		sp >= (ulong)p->kstack && sp < (ulong)p->kstack + KSTACK;
}

static void
regs(Ureg *ur)
{
	ulong *a;
	int i;

	if(ur == nil){
		puts0("none: the console process itself opened the monitor\n");
		return;
	}
	if(up != nil){
		putkv("proc ", up->pid);
		puts0(" ");
		putname(up->text, strlen(up->text) < KNAMELEN ? strlen(up->text) : KNAMELEN);
		puts0("\n");
	}else
		puts0("no process: the scheduler\n");
	puts0("pc ");
	putx(ur->pc);
	puts0(" ps ");
	putx(ur->ps);
	puts0(" sar ");
	putx(ur->sar);
	puts0("\n");
	a = &ur->a0;
	for(i = 0; i < 16; i++){
		puts0(i < 10 ? " a" : "a");
		putd(i, 0);
		puts0(" ");
		putx(a[i]);
		puts0(i%4 == 3 ? "\n" : "  ");
	}
	if(up != nil && onstack(up, ur->a1))
		trace(ur->a1, (ulong)up->kstack + KSTACK);
	else if(ur->a1 >= (ulong)_stack_top - KSTACK_RESERVE && ur->a1 < (ulong)_stack_top)
		trace(ur->a1, (ulong)_stack_top);
	else
		puts0("stack: not one of the kernel's\n");
}

static void
stack(char *s, Ureg *ur)
{
	Proc *p;
	char *e;
	ulong pid;

	pid = strtoul(s, &e, 10);
	p = e == s || *e != 0 ? nil : findproc(pid);
	if(p == nil){
		puts0("s and the pid of a process (p lists them)\n");
		return;
	}
	if(p == up){
		regs(ur);
		return;
	}
	if(!onstack(p, p->sched.sp)){
		puts0("it stopped on a stack that is not its own\n");
		return;
	}
	trace(p->sched.sp, (ulong)p->kstack + KSTACK);
}

static void
health(void)
{
	ulong sage, vage, n, secs;
	char *why;

	puts0("kernel ");
	puts0(kernversion());
	putkv("\nup ", clockuptimems()/1000);
	putkv(" s, tick ", m->ticks);
	putkv(", CPU at ", clockmhz);
	puts0(" MHz\nstarted by: ");
	puts0(resetname(resetcause()));
	puts0(safeboot ? " (safe boot)" : "");
	puts0(lastbad ? ", after a crash (/dev/crashlog)\n" : "\n");
	healthages(&sage, &vage);
	putkv("last progress: scheduler ", sage);
	putkv(" ms ago, Dis VM ", vage);
	putkv(" ms ago\nprocesses ", nprocs());
	putkv(" of ", conf.nproc);
	putkv(", deadlocks reported ", ndeadlock);
	sleepcounts(&n, &secs, &why);
	putkv("\nlight sleep: ", n);
	putkv(" times, ", secs);
	puts0(" s in all, last woken by ");
	puts0(why);
	puts0("\n");
}

static void
help(void)
{
	puts0("h  health: uptime, last progress, sleep\n"
		"p  processes (* had the CPU)\n"
		"l  who waits for a lock, and who has it\n"
		"m  memory\n"
		"r  registers and stack of what was running\n"
		"s pid  stack of a process\n"
		"c  close the monitor, the system goes on\n"
		"reboot  restart now\n");
}

/* ---- the command line ---- */

/* a line without its end, or -1 if nobody typed for Idlems */
static int
getline(char *buf, int n)
{
	uvlong t0;
	char b[2];
	int c, i;

	i = 0;
	b[1] = 0;
	t0 = clockus64();
	for(;;){
		wdtfeed();
		c = uartpollc();
		if(c < 0){
			if(clockus64() - t0 > (uvlong)Idlems*1000)
				return -1;
			continue;
		}
		t0 = clockus64();
		if(c == '\r' || c == '\n'){
			puts0("\n");
			buf[i] = 0;
			return i;
		}
		if(c == '\b' || c == 0x7F){
			if(i > 0){
				i--;
				puts0("\b \b");
			}
			continue;
		}
		if(c < ' ' || c > 0x7F || i >= n-1)
			continue;
		buf[i++] = b[0] = c;
		puts0(b);
	}
}

static void
monloop(void *a)
{
	Ureg *ur;
	char buf[32];

	ur = a;
	puts0("\nmonitor: the system is stopped. ? lists the commands, c goes on\n");
	for(;;){
		puts0("mon> ");
		if(getline(buf, sizeof buf) < 0){
			puts0("\nmonitor: nobody types\n");
			break;
		}
		if(strcmp(buf, "reboot") == 0){
			puts0("monitor: restarting\n");
			microdelay(50000);	/* the UART sends it */
			reboot();
		}
		if(strncmp(buf, "s ", 2) == 0){
			stack(buf+2, ur);
			continue;
		}
		if(buf[0] == 0)
			continue;
		if(strcmp(buf, "c") == 0)
			break;
		if(strcmp(buf, "h") == 0)
			health();
		else if(strcmp(buf, "p") == 0)
			procs();
		else if(strcmp(buf, "l") == 0)
			locks();
		else if(strcmp(buf, "m") == 0)
			memory();
		else if(strcmp(buf, "r") == 0)
			regs(ur);
		else
			help();
	}
	puts0("monitor: the system goes on\n");
}

/*
 * ur: what the interrupt found, or nil from the console process.  The time
 * in here is added to the ticks at the end, as after a light sleep.
 */
void
monitor(Ureg *ur)
{
	uvlong t0;
	int s, raw;

	s = splhi();
	t0 = clockus64();
	raw = uartraw;
	uartraw = 0;		/* /dev/eia0 may have the line: uartputc() */
	sleep_onstack(monloop, ur, _exc_stack_top);
	uartraw = raw;
	clockskip(clockus64() - t0);
	splx(s);
}
