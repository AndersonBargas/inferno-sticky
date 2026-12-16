#
# export current name space on a connection
#
# reTerminal Sticky: -k keyfile (and -C alg) authenticate the connection
# first, as styxlisten(1) does for a network listener, so that a file
# such as /dev/eia0 (9P over the USB-C serial) can be exported to
# authenticated clients only.  Without -k it behaves as before.
#

implement Export;

include "sys.m";
	sys: Sys;
include "draw.m";
include "keyring.m";
include "security.m";

Export: module
{
	init: fn(nil: ref Draw->Context, argv: list of string);
};

usage()
{
	sys->fprint(stderr(), "Usage: export [-a] [-k keyfile [-C alg]...] dir [connection]\n");
	raise "fail:usage";
}

init(nil: ref Draw->Context, argv: list of string)
{
	# usage: export dir [connection]
	sys = load Sys Sys->PATH;
	if(argv != nil)
		argv = tl argv;
	flag := Sys->EXPWAIT;
	keyfile: string;
	algs: list of string;
	for(; argv != nil && len hd argv && (hd argv)[0] == '-'; argv = tl argv)
		for(i := 1; i < len hd argv; i++)
			case (hd argv)[i] {
			'a' =>
				flag = Sys->EXPASYNC;
			'k' or 'C' =>
				# the value is the rest of this word or the next word
				c := (hd argv)[i];
				v := (hd argv)[i+1:];
				if(v == nil){
					argv = tl argv;
					if(argv == nil)
						usage();
					v = hd argv;
				}
				if(c == 'k')
					keyfile = v;
				else
					algs = v :: algs;
				i = len hd argv;
			* =>
				usage();
			}
	n := len argv;
	if (n < 1 || n > 2)
		usage();
	fd: ref Sys->FD;
	if (n == 2) {
		if ((fd = sys->open(hd tl argv, Sys->ORDWR)) == nil) {
			sys->fprint(stderr(), "export: can't open %s: %r\n", hd tl argv);
			raise "fail:open";
		}
	} else
		fd = sys->fildes(0);
	if (keyfile != nil)
		fd = authenticate(fd, keyfile, algs);
	if (sys->export(fd, hd argv, flag) < 0) {
		sys->fprint(stderr(), "export: can't export: %r\n");
		raise "fail:export";
	}
}

# Inferno authentication as the server (auth(2)): both ends prove they
# hold a certificate from the same signer; the client's name becomes this
# process's user, and the channel is encrypted and/or signed with alg.
authenticate(fd: ref Sys->FD, keyfile: string, algs: list of string): ref Sys->FD
{
	kr := load Keyring Keyring->PATH;
	auth := load Auth Auth->PATH;
	if(kr == nil || auth == nil){
		sys->fprint(stderr(), "export: can't load Keyring/Auth: %r\n");
		raise "fail:load";
	}
	if((e := auth->init()) != nil){
		sys->fprint(stderr(), "export: auth init: %s\n", e);
		raise "fail:auth";
	}
	if(keyfile[0] != '/' && !(len keyfile > 2 && keyfile[0:2] == "./"))
		keyfile = "/usr/" + user() + "/keyring/" + keyfile;
	ai := kr->readauthinfo(keyfile);
	if(ai == nil){
		sys->fprint(stderr(), "export: can't read %s: %r\n", keyfile);
		raise "fail:keyfile";
	}
	if(algs == nil)
		algs = getalgs();
	(nfd, who) := auth->server(algs, ai, fd, 1);
	if(nfd == nil){
		sys->fprint(stderr(), "export: authentication failed: %s\n", who);
		raise "fail:auth";
	}
	sys->fprint(stderr(), "export: client authenticated as %s\n", who);
	return nfd;
}

# every algorithm devssl (#D) offers, as styxlisten does
getalgs(): list of string
{
	sslctl := readfile("#D/clone");
	if(sslctl == nil)
		return "none" :: nil;
	sslctl = "#D/" + sslctl;
	(nil, algs) := sys->tokenize(readfile(sslctl + "/encalgs") + " " + readfile(sslctl + "/hashalgs"), " \t\n");
	return "none" :: algs;
}

readfile(f: string): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

user(): string
{
	fd := sys->open("/dev/user", Sys->OREAD);
	if(fd == nil)
		return "inferno";
	buf := array[64] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return "inferno";
	return string buf[0:n];
}

stderr(): ref Sys->FD
{
	return sys->fildes(2);
}
