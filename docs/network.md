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

Then, in the Sticky's shell:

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

## Next: the radio as `#l`

Phase 2 registers the WiFi station as a second `addethercard` type. It has the
same `transmit`/`etheriq` contract as `etheroe.c`, plus a `ctl` for the SSID and
the key. The rest of `/net` stays the same. The network credentials never go
into the repository: they are written to the card's ctl at run time, from
`/data` or by hand.
