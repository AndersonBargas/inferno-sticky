# Finding Stickys on the network: mDNS and DNS-SD (`ndb/mdns`)

`ndb/mdns` lets Stickys and other Inferno hosts find each other on the local
link with no `ndb` entry and no registry address typed by hand. It speaks
multicast DNS ([RFC 6762](https://www.rfc-editor.org/rfc/rfc6762)) and
DNS-based service discovery ([RFC 6763](https://www.rfc-editor.org/rfc/rfc6763)),
the same protocols as Bonjour on the Mac and Avahi on Linux, so those find the
Sticky too, and the Sticky finds them.

Neither Plan 9, 9front nor InferNode ships an mDNS responder, so this one was
written for the port. It is a plain Limbo program on top of `/net/udp`; the
only kernel change is multicast reception in the QEMU network card.

## What it does

| half | what |
|---|---|
| responder | answers for `<sysname>.local` (A and the reverse `in-addr.arpa` name) and for every service published through `ctl`: the `PTR`, `SRV` and `TXT` records of DNS-SD plus `_services._dns-sd._udp.local` |
| probing | before it claims a name it asks the link three times; if someone else holds it, the name becomes `name-2`, `name-3`... (the same for a service instance clashing later) |
| announcing | new names are announced twice, one second apart; `unpublish` sends a goodbye (TTL 0) |
| querier | keeps a cache (256 records at most) of everything heard on the link, flushed according to the cache-flush bit and the TTLs; asks the link on behalf of the files below |
| legacy unicast | a query from a port other than 5353 (`dig -p 5353`, simple resolvers) gets a unicast reply with the query id and a 10 s TTL |
| known answers | records the asker already lists with more than half their TTL left are not sent again |

Not done: IPv6 (`AAAA`), probe tie-breaking, and the continuous-query backoff
of RFC 6762 §5.2 (it asks when a file is read, when an address changes and,
with `-r`, once a minute).

## Files

`ndb/mdns` union-mounts itself after the network directory, like `cs`:

| file | use |
|---|---|
| `/net/mdns/ctl` | read: host name, addresses, watched types. Write (owner only): `publish instance type port [key=value...]`, `unpublish instance type`, `browse type...`, `host name`, `debug [0\|1]` |
| `/net/mdns/query` | the `/net/dns` protocol: write `name type` (`ip`, `ipv6`, `srv`, `txt`, `ptr`, `svc`, `all`), then read one answer per read, from the same open file |
| `/net/mdns/services` | read: every instance seen of the watched types (and of the types others announce), one per line: `instance type dialstring host [txt...]`. The read asks the link and answers after about a second |
| `/net/mdns/published` | read: the records this host answers for |

`ndb/cs` sends every name under `.local` to `/net/mdns/query` instead of
`/net/dns`, so any program that dials takes a `.local` name:
`mount tcp!sticky.local!564 /n/sticky` just works.

`ndb/mdnsquery name [type]` is the shell front end of the query file (type
`ip` by default, `svc` when the name starts with `_`).

## Usage

```
ndb/mdns [-d] [-h host] [-x net] [-r registry] [-b type]... [-p type!port]...
```

| flag | meaning |
|---|---|
| `-h` | host label (default: `/dev/sysname`, or `inferno` when that is empty) |
| `-p type!port` | publish `type` on `port` under the host name, e.g. `-p _styx._tcp!564` |
| `-b type` | a service type to watch (default `_styx._tcp`; repeatable) |
| `-r dir` | keep the registry mounted at `dir` in step: every watched instance found becomes an entry (address `tcp!ip!port`, attributes `name`, `mdns`, `host` and the TXT pairs), removed when its records expire |
| `-x net` | network directory (default `/net`) |
| `-d` | log queries, answers and registry changes |

A Sticky that serves its name space and says so:

```
; echo sticky > /dev/sysname          # or ndb/mdns -h sticky
; ndb/cs
; ndb/mdns -p _styx._tcp!564
; listen -A tcp!*!564 {export /} &
```

Another Inferno host on the link:

```
; ndb/cs; ndb/mdns
; ndb/mdnsquery _styx._tcp
sticky svc tcp!10.0.3.15!564
; mount -A tcp!sticky.local!564 /n/remote
; cat /net/mdns/services
sticky _styx._tcp tcp!10.0.3.15!564 sticky.local
'Mac do Anderson' _styx._tcp tcp!10.0.3.1!5640 host.local user=anderson
```

With the registry:

```
; mount -c {ndb/registry} /mnt/registry
; ndb/mdns -r /mnt/registry
; ndb/regquery -n mdns _styx._tcp
tcp!10.0.3.15!564
tcp!10.0.3.1!5640
```

More services, by hand. An instance name with spaces needs the quotes to reach
`ctl` (the shell eats one level), and `key=value` needs quotes because `=` is
special to the shell:

```
; echo publish '''Sticky da cozinha''' _styx._tcp 6564 'sala=cozinha' > /net/mdns/ctl
; echo unpublish '''Sticky da cozinha''' _styx._tcp > /net/mdns/ctl
```

From a Mac or Linux box on the same link:

```
$ dns-sd -B _styx._tcp                   # macOS
$ avahi-browse -rt _styx._tcp            # Linux
$ ping sticky.local
```

## The network card has to pass multicast

mDNS lives on the group `224.0.0.251` (MAC `01:00:5e:00:00:fb`). `ndb/mdns`
joins it with `addmulti` on its UDP conversation; the stack then asks the
card through the `multicast` hook of `#l`. Before this change the QEMU
`open_eth` driver (`os/esp32s3/etheroe.c`) had no such hook, so the join
failed and the card dropped every multicast frame. It now opens the card's
64-bit hash filter while any group is joined and leaves the exact filtering to
`devether`. It also keeps the MAC address QEMU loads into the card, so two
guests on one bridge (`-nic ...,mac=`) no longer share the same address.

The WiFi driver will need the same hook when it lands (on the ESP32 the
station receives multicast once the group is added to the MAC filter).

## Testing in QEMU

QEMU's user-mode network (slirp, `NET=1`) carries no multicast. A tap device
does: `NET=tap` in `scripts/runqemu.sh` puts the card on `tap0` (`TAP=` picks
another one, `MAC=` sets the address). On a Linux host, as root:

```sh
ip link add br0 type bridge && ip addr add 10.0.3.1/24 dev br0
for t in tap0 tap1; do ip tuntap add dev $t mode tap; ip link set $t master br0 up; done
ip link set br0 up
# avahi on the bridge: allow-interfaces=br0 in /etc/avahi/avahi-daemon.conf
NET=tap TAP=tap0 MAC=52:54:00:12:34:50 ./scripts/runqemu.sh out/flash-inferno-rootfs.bin
NET=tap TAP=tap1 MAC=52:54:00:12:34:51 ./scripts/runqemu.sh /tmp/flash-copy.bin
```

In each guest, `echo bind ether /net/ether0 > /net/ipifc/clone` and
`echo add 10.0.3.15 255.255.255.0 > /net/ipifc/0/ctl` (`.16` on the second).

Measured (2026-12-16, two QEMU guests and avahi 0.8 on one bridge):

| test | result |
|---|---|
| `avahi-resolve -n sticky.local` | `10.0.3.15` |
| `avahi-resolve -a 10.0.3.15` | `sticky.local` |
| `avahi-browse -rt _styx._tcp` | `sticky` on `sticky.local:564`; a `publish` with a TXT shows up with it, an `unpublish` removes it |
| `avahi-publish -s "Mac do Anderson" _styx._tcp 5640 user=anderson`, then `cat /net/mdns/services` on the guest | listed with `tcp!10.0.3.1!5640` and the TXT |
| `ndb/csquery tcp!host.local!5640` | `/net/tcp/clone 10.0.3.1!5640` |
| both guests started as `sticky` | the second probes, finds the name taken and becomes `sticky-2.local` |
| guest 2: `ndb/mdnsquery _styx._tcp`, `mount -A tcp!sticky.local!564 /n/remote` | finds guest 1 and mounts its name space over 9P |
| guest 2 with `-r /mnt/registry` | both services in `/mnt/registry/index`; the Mac one leaves the registry a few seconds after `avahi-publish` stops (its goodbye) |
| unicast query from port ≠ 5353 | reply with the same id and TTL 10 |
