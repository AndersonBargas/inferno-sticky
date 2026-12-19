/*
 * iOS entry point for the Inferno emu (inferno64sdl).
 *
 * SDL_main.h renames this main() to SDL_main and supplies the real main,
 * which starts UIApplicationMain and then calls us on the main thread.
 * We prepare a writable Inferno root under Documents/inferno (copied from
 * the read-only tree inside the app bundle), read a small config file and
 * hand a normal emu command line to emu_main (emu/port/main.c, compiled
 * with -Dmain=emu_main).  emu_main never returns: libinit() turns the
 * main thread into the SDL event loop.
 */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <CoreFoundation/CoreFoundation.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern void emu_main(int argc, char *argv[]);

static char bundleroot[PATH_MAX];	/* <App>.app/root (read-only) */
static char root[PATH_MAX];		/* Documents/inferno (writable) */

static int
copyfile1(const char *src, const char *dst, mode_t mode)
{
	char buf[64*1024];
	int in, out;
	ssize_t n;

	in = open(src, O_RDONLY);
	if(in < 0)
		return -1;
	out = open(dst, O_WRONLY|O_CREAT|O_TRUNC, (mode & 0777) | 0600);
	if(out < 0){
		close(in);
		return -1;
	}
	while((n = read(in, buf, sizeof buf)) > 0)
		if(write(out, buf, n) != n){
			n = -1;
			break;
		}
	close(in);
	close(out);
	return n < 0 ? -1 : 0;
}

/* merge src into dst: files from the bundle replace older copies, user files stay */
static void
copytree(const char *src, const char *dst)
{
	DIR *d;
	struct dirent *e;
	struct stat st;
	char s[PATH_MAX], t[PATH_MAX];

	mkdir(dst, 0755);
	d = opendir(src);
	if(d == NULL)
		return;
	while((e = readdir(d)) != NULL){
		if(strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		if(strcmp(e->d_name, ".version") == 0)	/* main copies it last */
			continue;
		snprintf(s, sizeof s, "%s/%s", src, e->d_name);
		snprintf(t, sizeof t, "%s/%s", dst, e->d_name);
		if(lstat(s, &st) < 0)
			continue;
		if(S_ISDIR(st.st_mode))
			copytree(s, t);
		else if(S_ISREG(st.st_mode))
			copyfile1(s, t, st.st_mode);
	}
	closedir(d);
}

static char*
readsmall(const char *path, char *buf, int n)
{
	int fd, r;

	buf[0] = 0;
	fd = open(path, O_RDONLY);
	if(fd < 0)
		return buf;
	r = read(fd, buf, n-1);
	close(fd);
	if(r < 0)
		r = 0;
	buf[r] = 0;
	return buf;
}

static void
mkdirp(const char *path)
{
	char p[PATH_MAX], *s;

	snprintf(p, sizeof p, "%s", path);
	for(s = p+1; *s; s++)
		if(*s == '/'){
			*s = 0;
			mkdir(p, 0755);
			*s = '/';
		}
	mkdir(p, 0755);
}

static int
findbundle(void)
{
	CFBundleRef b;
	CFURLRef u;
	char res[PATH_MAX];

	b = CFBundleGetMainBundle();
	if(b == NULL)
		return -1;
	u = CFBundleCopyResourcesDirectoryURL(b);
	if(u == NULL)
		return -1;
	if(!CFURLGetFileSystemRepresentation(u, true, (UInt8*)res, sizeof res)){
		CFRelease(u);
		return -1;
	}
	CFRelease(u);
	snprintf(bundleroot, sizeof bundleroot, "%s/root", res);
	return 0;
}

/*
 * Config: Documents/inferno/lib/ios/config, lines of key=value.
 * It is not in the bundle, so updates of the app never overwrite it.
 */
static char cfg_start[32] = "wm";	/* wm | sticky | shell */
static char cfg_sticky[256] = "tcp!192.168.1.128!6668";
static char cfg_scale[16] = "1";
static char cfg_image[16] = "256m";

static void
readconfig(void)
{
	char path[PATH_MAX], buf[4096], *line, *next, *eq, *v, *k;

	snprintf(path, sizeof path, "%s/lib/ios/config", root);
	readsmall(path, buf, sizeof buf);
	for(line = buf; line != NULL && *line; line = next){
		next = strchr(line, '\n');
		if(next != NULL)
			*next++ = 0;
		while(*line == ' ' || *line == '\t')
			line++;
		if(*line == '#' || (eq = strchr(line, '=')) == NULL)
			continue;
		*eq = 0;
		k = line;
		v = eq+1;
		v[strcspn(v, " \t\r#")] = 0;
		k[strcspn(k, " \t")] = 0;
		if(strcmp(k, "start") == 0)
			snprintf(cfg_start, sizeof cfg_start, "%s", v);
		else if(strcmp(k, "sticky") == 0)
			snprintf(cfg_sticky, sizeof cfg_sticky, "%s", v);
		else if(strcmp(k, "scale") == 0)
			snprintf(cfg_scale, sizeof cfg_scale, "%s", v);
		else if(strcmp(k, "image") == 0)
			snprintf(cfg_image, sizeof cfg_image, "%s", v);
	}
}

int
main(int argc, char *argv[])
{
	char path[PATH_MAX], dst[PATH_MAX], v1[128], v2[128], pimage[64];
	const char *home, *user;
	static char *eargv[16];
	int n;

	(void)argc;
	home = getenv("HOME");
	if(home == NULL || findbundle() < 0){
		fprintf(stderr, "inferno: no HOME or bundle\n");
		return 1;
	}
	snprintf(root, sizeof root, "%s/Documents/inferno", home);

	/* first launch, or a new build of the app: refresh the shipped files */
	snprintf(path, sizeof path, "%s/.version", bundleroot);
	readsmall(path, v1, sizeof v1);
	snprintf(path, sizeof path, "%s/.version", root);
	readsmall(path, v2, sizeof v2);
	if(v1[0] == 0 || strcmp(v1, v2) != 0){
		fprintf(stderr, "inferno: installing root %s -> %s\n", bundleroot, root);
		mkdirp(root);
		copytree(bundleroot, root);
		/* only now is the copy complete; if we die before, the next launch redoes it */
		snprintf(path, sizeof path, "%s/.version", bundleroot);
		snprintf(dst, sizeof dst, "%s/.version", root);
		copyfile1(path, dst, 0644);
	}

	/* the emu user is the iOS login ("mobile"); give it a home */
	user = getenv("USER");
	if(user == NULL || *user == 0)
		user = "mobile";
	snprintf(path, sizeof path, "%s/usr/%s/keyring", root, user);
	mkdirp(path);
	snprintf(path, sizeof path, "%s/usr/%s/tmp", root, user);
	mkdirp(path);
	snprintf(path, sizeof path, "%s/tmp", root);
	mkdirp(path);

	readconfig();
	setenv("INFERNO_FULLSCREEN", "1", 1);
	setenv("INFERNO_SCALE", cfg_scale, 1);

	snprintf(pimage, sizeof pimage, "-pimage=%s", cfg_image);
	n = 0;
	eargv[n++] = argv[0];
	eargv[n++] = "-r";
	eargv[n++] = root;
	eargv[n++] = "-c0";		/* iOS forbids JIT: interpret Dis */
	eargv[n++] = pimage;
	eargv[n++] = "sh";
	eargv[n++] = "/lib/ios/init";
	eargv[n++] = cfg_start;
	eargv[n++] = cfg_sticky;
	eargv[n] = NULL;

	emu_main(n, eargv);
	return 0;
}
