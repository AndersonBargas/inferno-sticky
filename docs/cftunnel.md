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
| TLS 1.3 | `appl/cmd/cftunnel/cftls.b` | TLS 1.3 client (RFC 8446) for both transports; X.509 chain checked against `/lib/cftunnel/ca.pem` |
| Cap'n Proto | `appl/lib/capnp.b` | reader and builder for the tunnel's RPC messages |

The cryptography is in the kernel's `Keyring` (C): AES-128-GCM, X25519, ECDSA
P-256 and P-384 (from InferNode), SHA-256 and HMAC. RSA signatures go through
`IPints`.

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
| `-f file` / `-t token` | the tunnel token (one of the two is required) |
| `-p auto\|quic\|http2` | the transport; `auto` (default) tries QUIC and falls back to HTTP/2 after three QUIC attempts that never registered, as `cloudflared` does when UDP is blocked |
| `-r host=service` | a local ingress rule (repeatable); the last argument, if any, is the catch-all service |
| `-i n` | the connection index, 0 to 3; run up to four `cftunnel` with different `-i` for redundancy |
| `-e addr` | a specific edge address (`tcp!198.41.192.7!7844`); by default the edge list of region1/region2 is walked |
| `-v` | verbose; `-v -v` also traces every QUIC packet |
| `-C file` | other roots to trust (for a test edge) |
| `-n` | no TLS (for a test edge only) |

The edge addresses are numeric (`198.41.192.x`, `198.41.200.x`, port 7844),
because `ndb/dns` is not in the image yet.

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

WARP private-network TCP (requests that name their own destination) is served
too.

For `127.0.0.1` to exist inside Inferno, bind the loopback interface once:

```
; echo bind loopback /dev/null > /net/ipifc/clone
; echo add 127.0.0.1 255.0.0.0 > /net/ipifc/1/ctl
```

## Remote access to the Sticky

Inferno has no `sshd`. Its remote access is 9P: you mount the Sticky's
namespace (files, devices, `/prog`) from another machine. Over a tunnel:

On the Sticky, export the namespace with authentication (see [`auth.md`](auth.md)
for the keys) and point the tunnel at it:

```
; styxlisten -k default 'tcp!*!564' export / &
; cftunnel -f /data/cftunnel.token -r sticky9p.example.com=tcp://127.0.0.1:564 &
```

On the other computer:

```
$ cloudflared access tcp --hostname sticky9p.example.com --url localhost:5640
```

and, from Inferno (`emu`) there:

```
; mount -k default -C rc4_256 tcp!127.0.0.1!5640 /n/sticky
; ls /n/sticky/prog
```

Put the hostname behind a Cloudflare Access policy as well, so only you get
through the edge.

## Testing without a Cloudflare account

`scripts/cftunnel/test.sh` boots the image in QEMU against a mock edge
(`scripts/cftunnel/mockedge`), which uses `cloudflared`'s own Cap'n Proto code
to play the edge's side: it registers the connection, pushes a remote
configuration, and sends HTTP (a 200 KB echo), WebSocket and TCP requests, over
plain HTTP/2, HTTP/2 on TLS 1.3, and QUIC:

```
$ ./scripts/cftunnel/test.sh            # all three modes
$ ./scripts/cftunnel/test.sh quic
$ TESTS=cfg,big SECS=90 ./scripts/cftunnel/test.sh quic   # 1 MB download
```

It needs Go and clones `cloudflared` into `/tmp/cloudflared` (or uses
`$CLOUDFLARED`). The mock edge's root goes into the image as
`/lib/cftunnel/test-ca.pem`, which is not versioned.

Measured in QEMU (emulated CPU, slirp network, so far slower than the device):

| mode | 200 KB POST echo | 1 MB GET |
|---|---|---|
| HTTP/2, plain | 3.7 s | |
| HTTP/2 on TLS 1.3 | 17 s | |
| QUIC | 18 s | 26 to 55 s |

## Limits

- One cipher suite, `TLS_AES_128_GCM_SHA256`, and X25519 key exchange: what the
  Cloudflare edge picks first. No session resumption and no 0-RTT.
- QUIC: no connection migration, no path MTU discovery (datagrams stay at 1200
  bytes), no DATAGRAM frames (so no UDP/ICMP proxying for WARP).
- No post-quantum key exchange (`cloudflared --post-quantum`).
- Not yet tested against the real edge: the Sticky's WiFi is not up. The QEMU
  tests use `cloudflared`'s RPC code and `quic-go`, the same libraries the edge
  speaks to.
