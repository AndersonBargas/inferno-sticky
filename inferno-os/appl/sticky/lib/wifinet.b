implement Wifinet;

#
# The Sticky's WiFi as files: see module/wifinet.m.  The radio side is
# the kernel's (os/esp32s3/wifi/wifi.c: scan, join with the essid and
# key written to the ctl, leave, and the state in ifstats); here are the
# known networks (/data/wifinets, attrdb), picking one, and the address
# after a join.
#

include "sys.m";
	sys: Sys;

include "draw.m";

include "sh.m";

include "sysset.m";
	sysset: Sysset;

include "wifinet.m";

Ether: con "/net/ether0";
Netsfile: con "/data/wifinets";
Pidfile: con "/tmp/dhcp.pid";
Offfile: con "/tmp/wifi.off";	# a Disconnect: no autojoin until a join

authnames := array[] of {
	"open", "wep", "wpa", "wpa2", "wpa/wpa2", "enterprise", "wpa3", "wpa2/wpa3",
	"wapi", "owe", "wpa3-ent192", "wpa3-ext", "wpa3-ext-mixed",
};

init()
{
	sys = load Sys Sys->PATH;
	sysset = load Sysset Sysset->PATH;
	if(sysset != nil)
		sysset->init();
}

# the lines of ifstats as (first word, rest of the line)
ifstats(): list of (string, string)
{
	s := readfile(Ether+"/ifstats", 4096);
	ll: list of (string, string);
	(nil, lines) := sys->tokenize(s, "\n");
	for(; lines != nil; lines = tl lines){
		(k, v) := word(hd lines);
		ll = (k, v) :: ll;
	}
	return ll;
}

present(): int
{
	for(ll := ifstats(); ll != nil; ll = tl ll)
		if((hd ll).t0 == "ssid")
			return 1;
	return 0;
}

status(): (int, string, int)
{
	link := 0;
	essid := "";
	rssi := 0;
	for(ll := ifstats(); ll != nil; ll = tl ll){
		(k, v) := hd ll;
		case k {
		"link" =>
			(f, nil) := word(v);
			link = int f;
		"ssid" =>
			essid = v;
		"rssi" =>
			rssi = int v;
		}
	}
	if(essid == "")
		link = 0;
	return (link, essid, rssi);
}

address(): string
{
	for(i := 0; i < 4; i++){
		s := readfile(sys->sprint("/net/ipifc/%d/status", i), 512);
		if(s == nil)
			continue;
		(nil, lines) := sys->tokenize(s, "\n");
		for(; lines != nil; lines = tl lines){
			(nf, f) := sys->tokenize(hd lines, " \t");
			if(nf >= 2 && hd f != "device" && hd f != "0.0.0.0" && hd f != "::")
				return hd f;
		}
	}
	return nil;
}

ctl(msg: string): string
{
	fd := sys->open(Ether+"/clone", Sys->OWRITE);
	if(fd == nil)
		return sys->sprint("no WiFi radio: %r");
	if(sys->fprint(fd, "%s", msg) < 0)
		return sys->sprint("%r");
	return nil;
}

scan(): (list of ref Ap, string)
{
	if((e := ctl("scan")) != nil)
		return (nil, e);
	return (lastscan(), nil);
}

# ap rssi chan auth bssid essid (the essid is the rest of the line);
# strongest first, one entry per essid
lastscan(): list of ref Ap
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
		(nil, a.essid) = word(v);
		if(a.essid == "")
			continue;	# hidden
		dup := 0;
		for(l := aps; l != nil; l = tl l)
			if((hd l).essid == a.essid){
				if(a.rssi > (hd l).rssi){
					(hd l).rssi = a.rssi;
					(hd l).channel = a.channel;
					(hd l).auth = a.auth;
				}
				dup = 1;
			}
		if(!dup)
			aps = a :: aps;
	}
	# sort, strongest first
	s: list of ref Ap;
	for(; aps != nil; aps = tl aps)
		s = insert(hd aps, s);
	return s;
}

insert(a: ref Ap, l: list of ref Ap): list of ref Ap
{
	if(l == nil || a.rssi > (hd l).rssi)
		return a :: l;
	return hd l :: insert(a, tl l);
}

authname(auth: int): string
{
	if(auth >= 0 && auth < len authnames)
		return authnames[auth];
	return string auth;
}

#
# Known networks
#

# /data/wifinets, attrdb(6), one entry per network, the most recent first:
#	essid='Casa' psk='the passphrase'
#	essid='Cafe' psk=''		an open network
#	essid=Lab psk=... auth=wpa3
known(): list of ref Net
{
	if(sysset == nil)
		return nil;
	l: list of ref Net;
	for(el := sysset->dbentries(Netsfile, "essid"); el != nil; el = tl el){
		n := ref Net("", "", 0);
		for(p := hd el; p != nil; p = tl p)
			case (hd p).t0 {
			"essid" =>	if(n.essid == "") n.essid = (hd p).t1;
			"psk" =>	n.psk = (hd p).t1;
			"auth" =>	n.wpa3 = (hd p).t1 == "wpa3";
			}
		if(n.essid != "")
			l = n :: l;
	}
	return revn(l);
}

lookup(essid: string): ref Net
{
	return find(essid, known());
}

find(essid: string, l: list of ref Net): ref Net
{
	for(; l != nil; l = tl l)
		if((hd l).essid == essid)
			return hd l;
	return nil;
}

# the most recent first
remember(n: ref Net): string
{
	if((e := check(n)) != nil)
		return e;
	l := n :: nil;
	for(k := known(); k != nil; k = tl k)
		if((hd k).essid != n.essid)
			l = hd k :: l;
	return save(revn(l));
}

forget(essid: string): string
{
	l: list of ref Net;
	for(k := known(); k != nil; k = tl k)
		if((hd k).essid != essid)
			l = hd k :: l;
	return save(revn(l));
}

save(l: list of ref Net): string
{
	if(sysset == nil)
		return "cannot load "+Sysset->PATH;
	s := "# /data/wifinets: known WiFi networks, attrdb(6), the most recent first\n";
	for(; l != nil; l = tl l){
		n := hd l;
		p := ("essid", n.essid) :: ("psk", n.psk) :: nil;
		if(n.wpa3)
			p = ("essid", n.essid) :: ("psk", n.psk) :: ("auth", "wpa3") :: nil;
		s += sysset->attrline(p)+"\n";
	}
	return writesecret(Netsfile, s);
}

check(n: ref Net): string
{
	b := array of byte n.essid;
	if(len b < 1 || len b > 32)
		return "a network name is 1 to 32 bytes";
	for(i := 0; i < len n.essid; i++)
		if(n.essid[i] < 16r20 || n.essid[i] == 16r7f)
			return "a network name has no control characters";
	if(n.psk != ""){
		p := len array of byte n.psk;
		if(p < 8 || p > 63)
			return "a password is 8 to 63 characters";
		for(i = 0; i < len n.psk; i++)
			if(n.psk[i] == '\n' || n.psk[i] == '\r')
				return "a password is one line";
	}
	return nil;
}

#
# Joining
#

# the network goes to the kernel through the ctl (wifi.c, wifi_ctl):
# join 'essid' 'key' [wpa3]; only a join that works is remembered
join(n: ref Net): string
{
	if((e := check(n)) != nil)
		return e;
	msg := "join "+tkquote(n.essid)+" "+tkquote(n.psk);
	if(n.wpa3)
		msg += " wpa3";
	sys->remove(Offfile);
	e = ctl(msg);
	msg = nil;
	(up, nil, nil) := status();
	if(e != nil || !up){
		if(e == nil)
			e = "could not join "+n.essid;
		return e;
	}
	remember(n);
	dhcp();
	return nil;
}

leave(): string
{
	fd := sys->create(Offfile, Sys->OWRITE, 8r644);
	fd = nil;
	return ctl("leave");
}

autojoin(): string
{
	if(!present())
		return "no WiFi radio";
	(up, nil, nil) := status();
	if(up)
		return nil;
	(ok, nil) := sys->stat(Offfile);
	if(ok >= 0)
		return "disconnected by hand";
	k := known();
	if(k == nil)
		return "no known network";
	(aps, e) := scan();
	# the kernel joins a network it lost by itself, and the scan waits
	# for that: a join here would take the address away
	(up, nil, nil) = status();
	if(up)
		return nil;
	if(e != nil)
		return e;
	for(; aps != nil; aps = tl aps)
		if((n := find((hd aps).essid, k)) != nil){
			sys->print("wifinet: joining %s\n", n.essid);
			return join(n);
		}
	return "no known network in range";
}

# (Re)start ip/dhcp: the old one (a lease of the previous network) goes,
# the interface is bound afresh, and a new ip/dhcp -r -m keeps the lease.
dhcp()
{
	pid := int readfile(Pidfile, 32);
	if(pid > 0){
		fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
		if(fd != nil)
			sys->fprint(fd, "killgrp");
	}
	killdhcp();
	for(i := 0; i < 4; i++){
		s := readfile(sys->sprint("/net/ipifc/%d/status", i), 128);
		if(s != nil && len s > 7 && s[0:7] == "device "){
			fd := sys->open(sys->sprint("/net/ipifc/%d/ctl", i), Sys->OWRITE);
			if(fd != nil)
				sys->fprint(fd, "unbind");
		}
	}
	sync := chan of int;
	spawn dhcpproc(sync);
	<-sync;
}

# Dhcpclient runs each exchange (dhcp1) in a process group of its own,
# so the killgrp above does not reach it: one that started at boot,
# before any network, outlives its ip/dhcp and holds udp!*!68, and the
# new ip/dhcp cannot announce the port.  Every process still running
# Dhcpclient (or ip/dhcp) goes too.
killdhcp()
{
	fd := sys->open("/prog", Sys->OREAD);
	if(fd == nil)
		return;
	for(;;){
		(n, d) := sys->dirread(fd);
		if(n <= 0)
			break;
		for(i := 0; i < n; i++){
			st := readfile("/prog/"+d[i].name+"/status", 256);
			(nf, f) := sys->tokenize(st, " \t\n");
			if(nf < 1)
				continue;
			for(; tl f != nil; f = tl f)
				;
			m := hd f;	# Module[$Sys]: the module it runs
			if(len m >= 4 && m[0:4] == "Dhcp"){
				cfd := sys->open("/prog/"+d[i].name+"/ctl", Sys->OWRITE);
				if(cfd != nil)
					sys->fprint(cfd, "killgrp");
			}
		}
	}
}

dhcpproc(sync: chan of int)
{
	# only the standard descriptors: see runproc in sysupdate.b
	pid := sys->pctl(Sys->NEWPGRP|Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	writefile(Pidfile, string pid);
	fd := sys->open("/net/ipifc/clone", Sys->ORDWR);
	if(fd == nil){
		sys->print("wifinet: /net/ipifc/clone: %r\n");
		sync <-= 0;
		return;
	}
	buf := array[16] of byte;
	n := sys->read(fd, buf, len buf);
	ifc := "0";
	if(n > 0)
		ifc = string buf[0:n];
	if(sys->fprint(fd, "bind ether %s", Ether) < 0){
		sys->print("wifinet: bind ether: %r\n");
		sync <-= 0;
		return;
	}
	fd = nil;
	sync <-= 1;
	c := load Command "/dis/ip/dhcp.dis";
	if(c == nil){
		sys->print("wifinet: cannot load ip/dhcp: %r\n");
		return;
	}
	sys->print("wifinet: dhcp on /net/ipifc/%s\n", ifc);
	{
		c->init(nil, "ip/dhcp" :: "-r" :: "-m" :: "/net/ipifc/"+ifc :: nil);
	}exception e{
	"*" =>
		sys->print("wifinet: ip/dhcp: %s\n", e);
	}
}

#
# Files
#

readfile(f: string, max: int): string
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[max] of byte;
	n := 0;
	while(n < len buf && (r := sys->read(fd, buf[n:], len buf - n)) > 0)
		n += r;
	s := string buf[0:n];
	for(i := 0; i < n; i++)
		buf[i] = byte 0;
	return s;
}

writefile(f, s: string)
{
	fd := sys->create(f, Sys->OWRITE, 8r644);
	if(fd != nil)
		sys->fprint(fd, "%s", s);
}

writesecret(f, s: string): string
{
	fd := sys->create(f, Sys->OWRITE, 8r600);
	if(fd == nil)
		return sys->sprint("cannot write %s: %r", f);
	b := array of byte s;
	r := sys->write(fd, b, len b);
	for(i := 0; i < len b; i++)
		b[i] = byte 0;
	if(r != len b)
		return sys->sprint("cannot write %s: %r", f);
	return nil;
}

# quoted for the kernel's tokenize(2): '...' with '' for a quote
tkquote(s: string): string
{
	q := "'";
	for(i := 0; i < len s; i++){
		if(s[i] == '\'')
			q += "'";
		q[len q] = s[i];
	}
	return q+"'";
}

splitline(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == '\n'){
			l := s[0:i];
			if(l != nil && l[len l-1] == '\r')
				l = l[0:len l-1];
			return (l, s[i+1:]);
		}
	return (s, nil);
}

word(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == ' ')
			return (s[0:i], s[i+1:]);
	return (s, "");
}

revn(l: list of ref Net): list of ref Net
{
	r: list of ref Net;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}
