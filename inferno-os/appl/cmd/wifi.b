implement Wifi;

#
# wifi -- the Sticky's wireless link from the shell: what it is joined
# to, what is in range, joining another network, leaving.
#
#	wifi [-i ether] [status]
#	wifi [-i ether] scan
#	wifi [-i ether] [-3] join essid	passphrase on standard input
#	wifi [-i ether] -n join essid		an open network: no passphrase
#	wifi [-i ether] leave
#	wifi known
#	wifi forget essid
#
# After InferNode's wifi (appl/cmd/wifi.b there; MIT, InferNode
# Copyright © 2026 NERV Systems), cut down to this
# port's driver: the radio's state and the last scan are lines in
# /net/ether0/ifstats, and its ctl takes scan, join 'essid' 'key'
# [wpa3], leave and roam (os/esp32s3/wifi/wifi.c, wifi_ctl).  join goes
# through lib/wifinet, as Virgil does: a network that joins is
# remembered in /data/wifinets (attrdb), which wmstart's autojoin tries
# at boot, and ip/dhcp starts on it.  WPA3-SAE (-3) needs an image built
# with WIFISAE=1.  The passphrase comes from standard input, never from
# an argument (arguments are readable in /prog).
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "string.m";
	str: String;
include "wifinet.m";
	wifinet: Wifinet;

Wifi: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

ether := "/net/ether0";

Ap: adt {
	rssi:	int;
	channel:	int;
	auth:	int;
	bssid:	string;
	essid:	string;
};

authname := array[] of {
	"open", "wep", "wpa", "wpa2", "wpa/wpa2", "enterprise", "wpa3", "wpa2/wpa3",
	"wapi", "owe", "wpa3-ent192", "wpa3-ext", "wpa3-ext-mixed",
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	str = load String String->PATH;
	arg := load Arg Arg->PATH;
	arg->init(argv);
	arg->setusage("wifi [-i ether] [status | scan | [-3|-n] join essid | leave | known | forget essid]");
	wpa3 := 0;
	open := 0;
	while((c := arg->opt()) != 0)
		case c {
		'i' =>	ether = arg->earg();
		'3' =>	wpa3 = 1;
		'n' =>	open = 1;
		* =>	arg->usage();
		}
	argv = arg->argv();
	cmd := "status";
	if(argv != nil){
		cmd = hd argv;
		argv = tl argv;
	}
	case cmd {
	"status" =>
		status();
	"scan" =>
		ctl("scan");
		scan();
	"join" =>
		if(len argv != 1)
			arg->usage();
		join(hd argv, wpa3, open);
	"leave" =>
		ctl("leave");
	"known" =>
		known();
	"forget" =>
		if(len argv != 1)
			arg->usage();
		lib();
		if((e := wifinet->forget(hd argv)) != nil)
			fail(e);
	* =>
		arg->usage();
	}
}

lib()
{
	wifinet = load Wifinet Wifinet->PATH;
	if(wifinet == nil)
		fail(sys->sprint("cannot load %s: %r", Wifinet->PATH));
	wifinet->init();
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "wifi: %s\n", s);
	raise "fail:error";
}

ctl(msg: string)
{
	fd := sys->open(ether+"/clone", Sys->OWRITE);
	if(fd == nil)
		fail(sys->sprint("%s/clone: %r", ether));
	if(sys->fprint(fd, "%s", msg) < 0)
		fail(sys->sprint("%s: %r", msg));
}

# the lines of ifstats as (first word, rest of the line)
ifstats(): list of (string, string)
{
	fd := sys->open(ether+"/ifstats", Sys->OREAD);
	if(fd == nil)
		fail(sys->sprint("%s/ifstats: %r", ether));
	s := "";
	buf := array[Sys->ATOMICIO] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		s += string buf[0:n];
	ll: list of (string, string);
	for(l := rev(lines(s)); l != nil; l = tl l){
		(k, v) := str->splitl(hd l, " ");
		if(v != nil)
			v = v[1:];
		ll = (k, v) :: ll;
	}
	return ll;
}

status()
{
	link := "0";
	essid := "";
	rssi := "";
	ap := "";
	for(ll := ifstats(); ll != nil; ll = tl ll){
		(k, v) := hd ll;
		case k {
		"link" =>	(link, nil) = str->splitl(v, " ");
		"ssid" =>	essid = v;
		"rssi" =>	rssi = v;
		"bssid" =>	ap = v;
		}
	}
	if(link != "1" || essid == ""){
		sys->print("not joined\n");
		return;
	}
	sys->print("%s\t%s dBm\t%s\n", essid, rssi, ap);
}

# ap rssi chan auth bssid essid... (the essid is the rest of the line)
scan()
{
	aps: list of ref Ap;
	for(ll := ifstats(); ll != nil; ll = tl ll){
		(k, v) := hd ll;
		if(k != "ap")
			continue;
		a := ref Ap;
		f: string;
		(f, v) = word(v);
		a.rssi = int f;
		(f, v) = word(v);
		a.channel = int f;
		(f, v) = word(v);
		a.auth = int f;
		(a.bssid, a.essid) = word(v);
		aps = insert(a, aps);
	}
	if(aps == nil){
		sys->print("nothing in range\n");
		return;
	}
	for(; aps != nil; aps = tl aps){
		a := hd aps;
		auth := string a.auth;
		if(a.auth >= 0 && a.auth < len authname)
			auth = authname[a.auth];
		essid := a.essid;
		if(essid == "")
			essid = "(hidden)";
		sys->print("%-24s %4d dBm  ch %-2d  %-10s %s\n", essid, a.rssi, a.channel, auth, a.bssid);
	}
}

# strongest first
insert(a: ref Ap, l: list of ref Ap): list of ref Ap
{
	if(l == nil || a.rssi > (hd l).rssi)
		return a :: l;
	return hd l :: insert(a, tl l);
}

join(essid: string, wpa3, open: int)
{
	if(len array of byte essid < 1 || len array of byte essid > 32)
		fail("an essid is 1 to 32 bytes");
	for(i := 0; i < len essid; i++)
		if(essid[i] < 16r20 || essid[i] == 16r7f)
			fail("an essid has no control characters");
	pass := "";
	if(!open){
		pass = readpass();
		n := len array of byte pass;
		if(n < 8 || n > 63)
			fail("a passphrase is 8 to 63 bytes (use -n for an open network)");
	}
	lib();
	if((e := wifinet->join(ref Wifinet->Net(essid, pass, wpa3))) != nil)
		fail(e);
	pass = nil;
	status();
}

readpass(): string
{
	buf := array[128] of byte;
	n := 0;
	stdin := sys->fildes(0);
	while(n < len buf){
		r := sys->read(stdin, buf[n:], 1);
		if(r <= 0 || buf[n] == byte '\n')
			break;
		n++;
	}
	if(n > 0 && buf[n-1] == byte '\r')
		n--;
	s := string buf[0:n];
	for(i := 0; i < len buf; i++)
		buf[i] = byte 0;
	return s;
}

known()
{
	lib();
	k := wifinet->known();
	if(k == nil){
		sys->print("none\n");
		return;
	}
	for(; k != nil; k = tl k){
		n := hd k;
		kind := "wpa2";
		if(n.psk == "")
			kind = "open";
		if(n.wpa3)
			kind = "wpa3";
		sys->print("%s\t%s\n", n.essid, kind);
	}
}

lines(s: string): list of string
{
	l: list of string;
	for(;;){
		(a, b) := str->splitl(s, "\n");
		if(a == "" && b == "")
			break;
		l = a :: l;
		if(b == "")
			break;
		s = b[1:];
	}
	return rev(l);
}

# the first word of s and the rest after one space
word(s: string): (string, string)
{
	(a, b) := str->splitl(s, " ");
	if(b != nil)
		b = b[1:];
	return (a, b);
}

rev(l: list of string): list of string
{
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}
