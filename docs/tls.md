# TLS: the client, its ciphers and what they cost

One TLS 1.3 client serves the whole system: `/dis/lib/cftls.dis`
(`inferno-os/appl/cmd/cftunnel/cftls.b`). Charon, the updater
([`ota.md`](ota.md)) and [`cftunnel`](cftunnel.md) use it. The arithmetic is
in C, in the kernel's `Keyring`.

## What it offers

| | first choice | for a server that does not take it |
|---|---|---|
| cipher suite | `TLS_CHACHA20_POLY1305_SHA256` | `TLS_AES_128_GCM_SHA256` |
| key exchange | X25519 | P-256 |

**ChaCha20-Poly1305** (RFC 8439, `libsec/port/ccpoly.c`) needs only 32-bit
adds, xors, rotates and multiplies. AES-GCM without AES instructions costs
over five times as many instructions a byte here, three quarters of them in
the authentication (GHASH). ChaCha20-Poly1305 also has no tables: its time
depends on the lengths alone. The server chooses, and some prefer AES
whatever the client's order is.

**X25519** costs a quarter of a P-256 exchange. The first ClientHello
carries an X25519 share only. A server that wants P-256 says so with a
HelloRetryRequest, and the client answers with a P-256 share: one more round
trip, but no P-256 key made for the servers that do not need it.

**QUIC** (cftunnel only) keeps AES-128-GCM and sends both shares, P-256
first: the header protection of `quic.b` is AES's, and the tunnel edge takes
no plain X25519. Over HTTP/2 the edge answers with a HelloRetryRequest.

The `Keys` and `Hs` adts of `module/cftls.m` did not change, so a `cftunnel`
package installed before keeps working with this client. The length of the
key tells the cipher (32 bytes: ChaCha20).

## Measuring

`tlsbench` runs the test vectors of the RFCs, then measures:

```sh
tlsbench                                # ciphers, hashes, key exchanges
tlsbench pypi.org /                     # opening a connection, and a GET
tlsbench www.uol.com.br /               # the same with a server that takes AES
```

It prints the CPU clock too. Compare runs at the same one
(`echo cpu 160 > /dev/power`).

In QEMU with `ICOUNT=2`, which counts instructions (4 ns each) and knows
nothing of caches or PSRAM:

| KB/s decrypting, by record size | 64 B | 1360 B | 16 KB |
|---|---|---|---|
| AES-128-GCM | 235 | 549 | 538 |
| ChaCha20-Poly1305 | 990 | 2611 | 2864 |

| ms each | |
|---|---|
| X25519, key or shared secret | 30 |
| P-256 key | 130 |
| P-256 shared secret | 118 |
| P-256 signature check | 238 |

These are ratios, not speeds: **the numbers on the device are still to be
taken.**

## Tests

| | |
|---|---|
| `scripts/test-ccpoly.sh` | on the host: RFC 8439's vectors, every length up to 256 bytes at every alignment, forged tags (CI) |
| `scripts/tlstest/build.sh`, `run.py` | in QEMU against `openssl s_server`: servers with one suite or one group, cookies, key updates; hosts given as arguments are tried too |
| `scripts/cftunnel/test.sh tls quic` | the tunnel against a mock edge, which takes P-256 and not X25519 |

With `run.py`, `raw.githubusercontent.com`, `pypi.org`, `nodejs.org` and
`registry.npmjs.org` chose ChaCha20, and `www.uol.com.br` AES-GCM; all five
took X25519 (December 2026).
