# The IP stack (`/net`)

Inferno's own IP stack (`os/ip`) is in the kernel: IPv4 and IPv6, TCP, UDP,
ICMP, ARP, DHCP from user space, and `dial`/`announce`/`listen`. It shows up the
usual Inferno way, as files under `/net`, so every Inferno program that talks
to the network (`mount`, `listen`, `export`, `ip/ping`, `netstat` and the rest)
works unchanged.

The stack needs a network card underneath. On the silicon that card will be the
WiFi radio (phase 2, still open: see the WiFi row in the README). Until then
the stack is exercised in QEMU, on the `open_eth` card that Espressif's QEMU
puts in the esp32s3 machine.

## Kernel pieces

| piece | what it does |
|---|---|
| `#I` (`os/ip/devip.c` and the rest of `os/ip`) | the IP stack, bound on `/net` at boot |
| `#l` (`os/esp32s3/devether.c`, `etherif.h`) | ethernet-like cards: `/net/ether0` with `clone`, `addr`, `stats`, `ifstats` |
| `os/esp32s3/etheroe.c` | the QEMU `open_eth` card (only in `QEMUETH=1` images; it does not exist on the chip); keeps the MAC QEMU gives it and passes multicast once a group is joined |
| `os/port/dial.c` | the kernel's `dial`/`announce`/`listen`, behind `sys->dial` and friends (they were stubs before) |
| `os/esp32s3/random.c` | kernel random numbers from the hardware RNG (`RNG_DATA_REG`); the IP stack picks ports and sequence numbers with it |
| `conf.c` of the board | `ipdevtab`, `etherdevtab`, the media (`ethermediumlink`, `loopbackmediumlink`) and `ipprotoinit` (TCP, UDP, ipifc, ICMP, ICMPv6) |

Three upstream bugs had to be fixed on the way. They only show up with gcc on a
32-bit target or with this board's small main pool:

* `iphash()` (`os/ip/ipaux.c`) did its `%` in signed `int`. A source port of
  32768 or more made the bucket negative, and the hash table write landed on
  TCP's timer lock. Every incoming TCP connection from an ephemeral port hung
  the kernel in `lockloop`.
* `Lroot` (`os/ip/ip.h`) went from 10 to 5. A route over the whole address
  space (the default route, or the `add :: ::` that `ip/dhcp` does) allocates
  one `Route` per tree. 1024 of them used up the main pool, and `smalloc` slept
  forever.
* The `Netlog` struct (`os/ip/netlog.c`) embedded both `Lock` and `Rendez`
  anonymously. gcc rejects the duplicate `Lock` member, so the `Rendez` now has
  a name.

## Trying it in QEMU

Build an image with the card and boot it with the network plugged in:

```sh
cd inferno-os/os/reterminal-sticky
make rootfs && make image INITMOD=/dis/sh.dis QEMUETH=1
cd ../../.. && ./scripts/mkflash.sh
NET=1 ./scripts/runqemu.sh out/flash-inferno-rootfs.bin
```

On the Sticky's default image `wm/wmstart` does the steps below by itself
at boot when there is a card (`ndb/dns`, `ndb/cs`, the `bind ether` and
`ip/dhcp -r -m`; see [`wm-home.md`](wm-home.md#network)). By hand, in a
UART-only image's shell:

```
; echo bind ether /net/ether0 > /net/ipifc/clone
; ip/dhcp /net/ipifc/0                       # QEMU's slirp hands out 10.0.2.15
; cat /net/ipifc/0/status
; ip/ping -n 3 10.0.2.2                      # the host, seen from inside
```

Without DHCP, pick the address by hand:

```
; echo add 10.0.2.15 255.255.255.0 > /net/ipifc/0/ctl
; echo add 0 0 10.0.2.2 > /net/iproute
```

### 9P over TCP, both ways

The Sticky as a file server. `runqemu.sh` forwards host port 5641 to the
guest's 564:

```
; listen -A tcp!*!564 {export /} &
```

From the host, any 9P client on `127.0.0.1:5641` sees the Sticky's whole
namespace, sensors included.

The Sticky as a client of a 9P server on the host (here on port 5640):

```
; mkdir /tmp/h
; mount -A tcp!10.0.2.2!5640 /tmp/h
; ls -l /tmp/h
```

`-A` means no authentication. Add `-R` on both ends (`mount -R`,
`styxlisten -R`) for a mount that survives the link dropping: see
[`9p-resilient.md`](9p-resilient.md). It is fine on a test network or a closed VLAN.
Authenticated `mount` and `listen` need the Keyring module in the kernel, and
that is a separate piece of work.

### Measured (QEMU, slirp)

| test | result |
|---|---|
| DHCP from slirp | 10.0.2.15/24, default route via 10.0.2.2 |
| `ip/ping 10.0.2.2` | replies |
| `export /` over TCP, read `/dis/sh.dis` from the host | 41262 bytes, identical, ~4.4 KB/s |
| `mount -A tcp!10.0.2.2!5640` of a host 9P server | `ls` and `cat` OK |

The throughput is QEMU's, not the stack's. The `open_eth` driver is polled once
per clock tick (10 ms), and the Dis VM runs slowly under emulation. The radio
driver will be interrupt-driven.

### Names instead of addresses

`ndb/mdns` answers for `<sysname>.local` and publishes services such as
`_styx._tcp`; with `ndb/cs` running, `mount tcp!sticky.local!564 /n/x` works
without an `ndb` entry. It needs multicast, which slirp does not carry: test
it on a tap device (`NET=tap`). See [`mdns.md`](mdns.md).

## The radio as `#l` (WiFi builds)

With `WIFI=3 WIFIPHY=1`, the WiFi station is the card `wifi`, `#l0`
(`os/esp32s3/wifi/etherwifi.c`). The blob does the 802.11 side and moves
Ethernet II frames: it calls our rx callback with each data frame, and
`esp_wifi_internal_tx` takes the frames we send. The supplicant is
`wifi/wpa.c` (WPA2-PSK).

The kernel reads no file for the network: it joins what is written to the
card's ctl (`join 'essid' 'passphrase' [wpa3]`, or `essid`, `key`, `wpa3 on`
and a bare `join`), associates, waits up to 20 s, and hands the link to `#l0`.
At boot it only scans; `wm/wmstart` joins the strongest known network in range
(`/data/wifinets`, attrdb, [settings.md](settings.md)). A machine that imports
the Sticky's `/net` joins a network with the same messages. The credentials
stay on the device and never go into the repository.

```
; echo bind ether /net/ether0 > /net/ipifc/clone
; ip/dhcp /net/ipifc/0
; ip/ping -n 3 1.1.1.1
; cat /net/ether0/stats                      # link 1 while associated
```

### Measured on the Sticky (round 29)

| test | result |
|---|---|
| association | WPA2-PSK, CCMP pairwise, TKIP group, power save off |
| DHCP | 192.168.1.128/24, default route via 192.168.1.1, in ~2 s |
| `ip/ping` to the gateway and to 1.1.1.1 | 3/3 each |

That test network isolates its clients from each other, so only outbound
traffic was tested there. Still to do:

* a DNS client in the root FS (there is no `ndb/dns` yet);
* mDNS over WiFi (the multicast path is in place; it needs a network that
  carries it);
* WPA3 (SAE), PMF and 64-hex PSKs;
* modem power save: it follows the energy profile (off in `performance`, modem sleep in `balanced` and `saver`, after the association). It lost the AP's beacons in round 25, so the second beacon timeout with it on and a good signal turns it off until reboot (`ps none` in `/net/ether0/ifstats`, a `wifi: beacon lost` line on the console).

## The `wifi` command

`wifi` (appl/cmd/wifi.b, after InferNode's) shows and changes the link from the shell:

```
; wifi                         # joined network and RSSI, or "not joined"
; wifi scan                    # what is in range, strongest first (about 3 s)
; echo passphrase | wifi join 'My Network'     # joins, then remembers it
; echo passphrase | wifi -3 join 'My Network'  # asks for WPA3-SAE (WIFISAE=1 images)
; wifi -n join 'Cafe'          # an open network
; wifi leave
; wifi known                   # the known networks, most recent first
; wifi forget 'My Network'     # drops it from /data/wifinets
```

The passphrase comes from standard input, never from an argument (arguments are readable in `/prog`). `join` goes through `lib/wifinet`, as Virgil does: a network that joins is remembered in `/data/wifinets`, which the next boot tries, and `ip/dhcp` starts on it.

Under the command, the driver takes `scan`, `essid`, `key`, `wpa3`, `join`, `leave` and `roam on|off` written to `/net/ether0/clone` (quoted as in `tokenize(2)`). `/net/ether0/ifstats` lists the state (`link`, `ssid`, `rssi`, `reason` of the last disconnect, `bssid` and channel of the access point, `roam` with the count of moves and rejoins) and one `ap rssi channel auth bssid essid` line per network of the last scan.

## Networks of several access points (mesh)

A mesh is one network name on several access points (BSSIDs), and the station chooses. `wifikeep`, a kernel process in `wifi/wifi.c`, does this once user space has joined a network:

* **A lost link is joined again at once**, to the strongest access point of the network. The addresses and the open connections stay. This also covers an access point that sends the Sticky away so that it moves (steering); one that does it within 30 s of the join is left for another. After five attempts (about a minute, more if they time out) the network counts as gone, and `wm/wmstart` looks for a known one every two minutes, as before.
* **A weak signal starts a search.** The RSSI is read every 5 s. With an average of -70 dBm or less, a scan (about 3 s) looks for an access point of the same network that is at least 8 dB stronger, and the Sticky moves there. A scan that finds nothing doubles the wait for the next one, from 30 s to 10 min; losing 6 dB more brings it back to 30 s.

The rules are in `wifi/roam.c`, which `scripts/test-roam.sh` runs on the host. `echo roam off > /net/ether0/clone` turns the search off until reboot. The console says `wifi: roam:` for a move and `wifi: link lost` for a rejoin.

The Sticky does not announce 802.11k, 802.11v or 802.11r, so an access point cannot suggest a move, only force one, and a move is a full association with its 4-way handshake. It is also only a station: it does not repeat the network for others (ESP-WIFI-MESH).
