# cftunnel: Cloudflare Tunnel on the Sticky

`cftunnel` is a Cloudflare Tunnel client written in Limbo. It does the part of
`cloudflared` that a small machine needs: it dials the Cloudflare edge, registers
a connection for a named tunnel, and serves what the edge sends. With it the
Sticky can be reached from anywhere through `https://<your hostname>`, or through
`cloudflared access tcp`, without opening a port on the local network.

The original `cloudflared` is a ~40 MB Go binary and cannot run here. `cftunnel`
speaks the same protocol natively, in about 125 KB of Dis:

| piece | file | what it does |
|---|---|---|
| `cftunnel` | `appl/cmd/cftunnel/cftunnel.b` | token, registration (Cap'n Proto RPC), ingress rules, origins, reconnects |
| HTTP/2 | `appl/cmd/cftunnel/h2.b` | the HTTP/2 transport (RFC 9113): the edge is the client, the Sticky the server |
| HPACK | `appl/cmd/cftunnel/hpack.b` | header compression (RFC 7541) with Huffman |
| QUIC | `appl/cmd/cftunnel/quic.b` | QUIC v1 (RFC 9000/9001/9002): packet protection, streams, flow control, ACKs, loss recovery, NewReno, key update |
| TLS 1.3 | `appl/cmd/cftunnel/cftls.b` | TLS 1.3 client (RFC 8446) for both transports; X.509 chain checked against the package's `ca.pem`; this one stays in the system (`/dis/lib/cftls.dis`), the updater and the browser use it too |
| Cap'n Proto | `appl/lib/capnp.b` | reader and builder for the tunnel's RPC messages |

The cryptography is in the kernel's `Keyring` (C): ChaCha20-Poly1305, AES-128-GCM,
X25519, ECDSA P-256 and P-384 (from InferNode), SHA-256 and HMAC. RSA signatures go through
`IPints`.

## Installing it: a service

`cftunnel` is not in the system image. It is a package of the catalog
([`apps/cftunnel`](../apps/cftunnel/app)), of the kind that runs in the
background: a **service** ([`apps/README.md`](../apps/README.md#services)).

1. **Virgil → Services → Get services → Cloudflare Tunnel → Install**
   (110 KB, into `/data/apps/cftunnel` or the microSD card).
2. **Virgil → Services → Cloudflare Tunnel**:
   * *Tunnel token*: the token of a named tunnel (below), typed on the
     on-screen keyboard. The service does not start without it, and Virgil
     refuses what does not look like a token (`eyJ...`). The package's
     [`service.json`](../apps/cftunnel/service.json) declares this field;
     the value is kept in `/data/config` (`service=cftunnel token=...`);
   * *Start at boot*: on, and the tunnel comes up by itself once the Wi-Fi
     has an address;
   * *Start* / *Stop*. While it runs the page shows the connections
     registered at the edge; the toolbar shows a cloud.

The same from a shell: `service` lists the services, `service start
cftunnel`, `service stop cftunnel`, `service status cftunnel`, `service auto
cftunnel`, `service set cftunnel token eyJ...`.

A connection that drops is made again by `cftunnel` itself. If the program
fails, it is started again up to five times
([`apps/README.md`](../apps/README.md#a-service-that-fails)).

The service runs `cftunnel -t token inferno_wm`: the Sticky's own screen in
the browser (below), on every hostname of the tunnel that the dashboard
gives no route of its own.

### The screen in the browser: `inferno_wm`

`inferno_wm` is a page with the window system's screen, at the panel's own
resolution (400x240 on the reTerminal Sticky, whatever the display reports
elsewhere) and its 16 greys, scaled up by the browser. A click or a touch on
it is a touch on the Sticky: the page sends pointer events, `cftunnel` writes
them to `/dev/pointer`. The screen goes out in strips of 16 rows, run-length
coded, and only the strips that changed, looked at every 400 ms; two viewers
at most.

**It asks for no password.** Whoever opens the address controls the Sticky,
so put the hostname behind a Cloudflare Access policy (Zero Trust → Access →
Applications) until the page has a login of its own.

In the dashboard: a published application route of type HTTP with the URL
`http://inferno_wm`. A request that only the dashboard's catch-all rule
(`http_status:404`) would answer gets the service named on the command line
instead, so a hostname pointed at the tunnel shows the screen without a
route.

The rest of this document describes the command itself. To run it by hand
with other options, join the package's files to `/dis` first:

```
; cd /data/apps/cftunnel; bind -a dis /dis; bind -a dis/lib /dis/lib
; cftunnel -v hello_world &
```

## Quick start: no account, a shell in the browser

Without a token `cftunnel` asks Cloudflare for a *quick tunnel*, as
`cloudflared tunnel --url` does: `api.trycloudflare.com` hands out a temporary
tunnel and a random `https://….trycloudflare.com` address. With the
`inferno_shell` service, that address opens a terminal page in the browser;
after the password it is an Inferno `sh` on the Sticky.

```
; echo 'a long password' > /data/cftunnel.pass     # once; 8 characters or more
; ndb/dns; ndb/cs                                   # names, for api.trycloudflare.com
; cftunnel inferno_shell &
cftunnel: your quick tunnel is at https://words-words-words.trycloudflare.com
```

Open that address, type the password, and type commands at the `>` prompt
(up and down walk the history). The address is public, so the password is what
keeps others out: a wrong one costs 2 s, and 30 s after five in a row. The
shell runs with `cftunnel`'s name space, in a process group of its own that
is killed when the page closes. Quick tunnels get a new address each time and carry no
uptime guarantee; Cloudflare's terms apply.

`inferno_shell` works the same behind a named tunnel: in the dashboard, a
published application route of type HTTP with the URL `http://inferno_shell`
(the dashboard only takes URLs, and its routes replace the local `-r` rules),
or `-r host=inferno_shell` when the tunnel is configured locally. Put such a
hostname behind a Cloudflare Access policy as well.

## Getting a token

In the Cloudflare dashboard (Zero Trust, Networks, Tunnels) create a tunnel of
type *Cloudflared*, and copy the token from the install command it shows (the
long string after `--token`). With `cloudflared` on another computer,
`cloudflared tunnel token <name>` prints it too.

Keep it in `/data`, which survives reboots:

```
; echo 'eyJhIjoi...' > /data/cftunnel.token
```

The token is a secret: whoever has it can serve your hostnames.

## Running it

```
; cftunnel -f /data/cftunnel.token &
```

Options:

| option | meaning |
|---|---|
| `-f file` / `-t token` | the tunnel token; without one, a quick tunnel |
| `-c n` | connections to the edge, 1 to 4 (default 2 with a token, one per region; 1 for a quick tunnel). `cloudflared` opens 4; each costs about 140 KB of heap here |
| `-P file` | the password file of `inferno_shell` (default `/data/cftunnel.pass`) |
| `-w password` | the password itself (what the service passes) |
| `-q addr` | the quick-tunnel service (for a test edge) |
| `-p auto\|quic\|http2` | the transport; `auto` (default) tries QUIC and falls back to HTTP/2 after three QUIC attempts that never registered, as `cloudflared` does when UDP is blocked |
| `-r host=service` | a local ingress rule (repeatable); the last argument, if any, is the catch-all service |
| `-i n` | the first connection index (default 0); `-i` plus `-c` stays within 0 to 3 |
| `-e addr` | a specific edge address (`tcp!198.41.192.7!7844`); by default the edge list of region1/region2 is walked |
| `-v` | verbose; `-v -v` also traces every QUIC packet |
| `-C file` | other roots to trust (for a test edge) |
| `-n` | no TLS (for a test edge only) |

The edge addresses are numeric (`198.41.192.x`, `198.41.200.x`, port 7844), so a
named tunnel needs no DNS; a quick tunnel needs `ndb/dns` and `ndb/cs` for
`api.trycloudflare.com`.

Set the clock (from the RTC or the network) before starting: certificate
validity dates are only checked when the clock reads 2025 or later, so with an
unset clock an expired certificate would go unnoticed.

## Ingress: what gets served

Routes configured in the dashboard (*Public hostnames*) reach `cftunnel` as
remote configuration and take precedence over local `-r` rules. Each rule maps a
hostname (and optionally a path) to a service:

| service | what happens |
|---|---|
| `http://host:port` | the request goes to that HTTP server (on the Sticky: `http://127.0.0.1:port`) |
| `tcp://host:port`, `ssh://host:port`, `rdp://`, `smb://` | WebSocket bridged to a TCP connection: for `cloudflared access tcp/ssh` and the browser SSH of Cloudflare Access |
| `http_status:N` | answers with status N |
| `hello_world` | a test page from the Sticky |
| `inferno_shell` (or `http://inferno_shell`) | a terminal page and, over its WebSocket, an Inferno shell after a password (see above) |
| `inferno_wm` (or `http://inferno_wm`) | the window system's screen as a page, with touch; no password (see above) |

WARP private-network TCP (requests that name their own destination) is served
too.

For `127.0.0.1` to exist inside Inferno, bind the loopback interface once:

```
; echo bind loopback /dev/null > /net/ipifc/clone
; echo add 127.0.0.1 255.0.0.0 > /net/ipifc/1/ctl
```

## Remote access to the Sticky

Inferno's remote access is 9P: you mount the Sticky's namespace (files,
devices, `/prog`) from another machine. Over a named tunnel, with Cloudflare
Access doing the authentication:

On the Sticky, serve 9P on the loopback interface only (a listener on
`tcp!127.0.0.1!564` refuses connections from the LAN; checked in QEMU), so the
tunnel is the only way in:

```
; echo bind loopback /dev/null > /net/ipifc/clone
; echo add 127.0.0.1 255.0.0.0 > /net/ipifc/1/ctl
; styxlisten -A 'tcp!127.0.0.1!564' export / &
; cftunnel -f /data/cftunnel.token &
```

In the Zero Trust dashboard: a published application route, hostname for
example `sticky9p.example.com`, type TCP, URL `tcp://127.0.0.1:564`; then an
Access application (self-hosted) on that hostname with a policy that allows
only you. **Without the Access application anyone who knows the hostname
mounts the Sticky**, because `-A` serves without authentication.

On the other computer (`cloudflared` opens a browser for the Access login the
first time):

```
$ cloudflared access tcp --hostname sticky9p.example.com --url localhost:5640
```

and, from Inferno there (`emu`, or InferNode):

```
; mount -A tcp!127.0.0.1!5640 /n/sticky
; ls /n/sticky/prog
```

Inferno's own certificate authentication (`styxlisten -k`, `mount -k`, see
[`auth.md`](auth.md)) works between two classic Inferno nodes. InferNode
dropped it (ed25519 certificates and a post-quantum key exchange that refuses
classic peers), so between InferNode and the Sticky use Access as above.

## Testing without a Cloudflare account

`scripts/cftunnel/test.sh` boots the image in QEMU against a mock edge
(`scripts/cftunnel/mockedge`), which uses `cloudflared`'s own Cap'n Proto code
to play the edge's side: it registers the connection, pushes a remote
configuration, and sends HTTP (a 200 KB echo), WebSocket and TCP requests, over
plain HTTP/2, HTTP/2 on TLS 1.3, and QUIC; the `quick` mode also plays
`api.trycloudflare.com` and logs in to `inferno_shell` (a wrong password, then
`echo`), and the `wm` mode boots the window system, opens `inferno_wm`, reads
the screen and taps the start menu through it:

```
$ ./scripts/cftunnel/test.sh            # all five modes
$ ./scripts/cftunnel/test.sh quic
$ TESTS=cfg,big SECS=90 ./scripts/cftunnel/test.sh quic   # 1 MB download
```

It needs Go and the QEMU of `qemu/build.sh` (the OTA layout needs its patches),
and clones `cloudflared` into `/tmp/cloudflared` (or uses
`$CLOUDFLARED`). The mock edge's root goes into the image as
`/lib/cftunnel/test-ca.pem`, which is not versioned; the package's own files
(built with `scripts/mkapps.py cftunnel`) are put in the image for the run
and taken out again.

Measured in QEMU (emulated CPU, slirp network, so far slower than the device):

| mode | 200 KB POST echo | 1 MB GET |
|---|---|---|
| HTTP/2, plain | 3.7 s | |
| HTTP/2 on TLS 1.3 | 17 s | |
| QUIC | 18 s | 26 to 55 s |

## On the real edge

Tested on the Sticky over WiFi (2026-12-16):

- A quick tunnel with `inferno_shell` registers over QUIC (`gru11`) and the page
  opens from the `trycloudflare.com` address. The name took about 3.5 minutes to
  appear in DNS; asking earlier caches a negative answer for a while.
- A named tunnel with `-f /data/cftunnel.token` opens its two default
  connections over QUIC to both regions (`gru11`, `gru22`), and the dashboard
  shows the tunnel as Healthy.
- The edge only accepts the key-exchange groups `cloudflared` offers
  (X25519MLKEM768 and P-256), not plain X25519. Over QUIC `cftls` sends a
  P-256 share at once; over HTTP/2 it sends X25519 first and the edge has to ask
  for P-256 (HelloRetryRequest), one more round trip. That retry is tested
  against the mock edge only, not yet against Cloudflare's.

## Memory

Flow control bounds what waits in memory: the edge may send 128 KB per stream
and 512 KB per connection ahead of what the local service has read (QUIC; on
HTTP/2, 64 KB per stream and 512 KB per connection). Outgoing data waits in
8 KB pieces for the congestion window, and sent packets are kept until they are
acknowledged. In QEMU one idle connection and the loaded modules take about
500 KB of heap; each further connection about 140 KB.

## Limits

- QUIC has one cipher suite, `TLS_AES_128_GCM_SHA256`; HTTP/2 offers
  ChaCha20-Poly1305 too ([`tls.md`](tls.md)). No session resumption and no
  0-RTT.
- QUIC: no connection migration, no path MTU discovery (datagrams stay at 1200
  bytes), no DATAGRAM frames (so no UDP/ICMP proxying for WARP).
- No post-quantum key exchange (`cloudflared --post-quantum`).
