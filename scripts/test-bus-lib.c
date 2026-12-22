/* the kernel of test-bus.h */
#include "test-bus.h"
#undef long
int	vsnprintf(char*, unsigned long, const char*, va_list);

Proc	hostproc;
uvlong	now = 5000000;
ulong	hostmux[64];
int	scrscale = 2;
jmp_buf	errs[32];
int	nerrs;
char	*errstr;

Mach*
hostmach(void)
{
	static Mach m;

	m.ticks = now/10000;
	return &m;
}

/* Inferno's formats: `u' is a flag */
static int
format(char *s, int n, char *f, va_list a)
{
	char g[2000], *p;

	for(p = g; *f && p < g + sizeof g - 3; f++){
		*p++ = *f;
		if(*f != '%')
			continue;
		for(f++; *f == '.' || *f == '#' || *f >= '0' && *f <= '9'; f++)
			*p++ = *f;
		if(f[0] == 'l' && f[1] == 'l'){
			*p++ = 'l';
			*p++ = 'l';
			f += 2;
		}
		while(*f == 'l' || *f == 'u' && (f[1] == 'x' || f[1] == 'd'))
			f++;
		*p++ = *f;
	}
	*p = 0;
	return vsnprintf(s, n, g, a);
}

void
print(char *f, ...)
{
	char o[2000];
	va_list a;

	if(getenv("V") == nil)
		return;
	va_start(a, f);
	format(o, sizeof o, f, a);
	va_end(a);
	printf("[%d.%03d] %s", (int)(now/1000000), (int)(now/1000%1000), o);
}

char*
seprint(char *s, char *e, char *f, ...)
{
	va_list a;
	int n;

	va_start(a, f);
	n = format(s, e-s, f, a);
	va_end(a);
	return n >= e-s ? e-1 : s+n;
}

int
snprint(char *s, int n, char *f, ...)
{
	va_list a;

	va_start(a, f);
	n = format(s, n, f, a);
	va_end(a);
	return n;
}

int return0(void *a) { return 0; }
void microdelay(int us) { now += us; }
void delay(int ms) { now += (uvlong)ms*1000; }

void
qlock(QLock *q)
{
	if(q->held++){
		printf("FAIL qlock already held\n");
		error("deadlock");
	}
}

void
qunlock(QLock *q)
{
	q->held--;
}

void
nexterror(void)
{
	longjmp(errs[--nerrs], 1);
}

void
error(char *s)
{
	errstr = s;
	nexterror();
}
