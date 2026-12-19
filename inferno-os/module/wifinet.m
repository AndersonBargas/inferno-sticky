#
# The Sticky's WiFi as files, for wm/virgil and wm/wmstart.
#
#	/net/ether0/ifstats	the radio: link, ssid, rssi, and one "ap"
#				line per network of the last scan
#	/net/ether0/clone	takes scan, join (with /data/wifi) and leave
#	/data/wifi		the network the kernel joins at boot and on
#				"join": essid, passphrase (empty: open) and
#				an optional "wpa3" line (appl/cmd/wifi.b)
#	/data/wifinets		the known networks, one block each:
#					ssid <essid>
#					psk <passphrase>	(empty: open)
#					wpa3			(optional)
#				and a blank line between blocks
#	/tmp/dhcp.pid		the process (group) of the running ip/dhcp
#
# Passphrases never go into arguments (they are readable in /prog) and the
# files are created 0600.
#
Wifinet: module
{
	PATH:	con "/dis/lib/wifinet.dis";

	Ap: adt {
		essid:	string;
		rssi:	int;
		channel:	int;
		auth:	int;	# 0 open, 3 wpa2, 6 wpa3... (wifi_auth_mode_t)
	};

	Net: adt {
		essid:	string;
		psk:	string;
		wpa3:	int;
	};

	init:	fn();
	present:	fn(): int;		# there is a WiFi radio
	status:	fn(): (int, string, int);	# link up, essid, rssi
	address:	fn(): string;		# the IP address, or nil
	scan:	fn(): (list of ref Ap, string);	# new scan, strongest first
	lastscan:	fn(): list of ref Ap;	# the last scan, no new one
	authname:	fn(auth: int): string;

	known:	fn(): list of ref Net;
	remember:	fn(n: ref Net): string;
	forget:	fn(essid: string): string;
	lookup:	fn(essid: string): ref Net;

	join:	fn(n: ref Net): string;	# write /data/wifi, join, renew the address
	leave:	fn(): string;
	autojoin:	fn(): string;		# not joined: the strongest known network in range
	dhcp:	fn();			# (re)start ip/dhcp -r -m in a group of its own
};
