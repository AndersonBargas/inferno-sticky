# 9P that survives the network going away

A 9P mount over TCP dies with its TCP connection. On Wi-Fi that happens all
the time: the Sticky walks out of range, the access point restarts, the radio
roams. Worse, a lost Wi-Fi link usually does not reset the connection; it just
goes quiet, so the mount hangs until TCP gives up, which in Inferno's stack
takes about 12 minutes.

`mount -R` and `styxlisten -R` put an **aan link** (after Plan 9's `aan(8)`,
"always available network") between 9P and TCP. The link outlives the TCP
connection under it:

* both ends send a small keepalive frame every 2 s, and a link that has heard
  nothing for 10 s counts as dead (an error or a reset counts at once);
* the client dials again (every 0.25 s, backing off to 4 s) and both ends say
  how much they have received;
* every block written is numbered and kept until the other end acknowledges
  it, so what was in flight when the link died is sent again.

The programs above the link see one unbroken byte stream. 9P keeps its fids,
its open files and its outstanding requests: a `cat` that was running when the
link died simply waits and finishes when the link comes back. An SSL layer
pushed by `-C` keeps its keys and its sequence numbers, so **the authenticated,
encrypted mount works unchanged**: authentication happens once, over the link,
and is not repeated on a reconnection.

## Use

Server (another Sticky, or an Inferno host with this tree's `.dis` files):

```
styxlisten -R -k default tcp!*!564 export /
styxlisten -R -A tcp!*!564 export /        # no authentication
```

Client:

```
mount -R -C aes_256_gcm -k default tcp!10.0.2.2!564 /n/remote
mount -R -A tcp!10.0.2.2!564 /n/remote
```

`-v` on either side logs the link events on standard error:

```
aan: client eb2857f9: link lost: nothing heard for 10160 ms
aan: client eb2857f9: redial: no reply to hello
aan: client eb2857f9: link back after 15040 ms, resending 1 blocks
```

Both ends must use `-R`: an aan client cannot talk to a plain `styxlisten`
and the other way round (the client says `no reply to hello`, the server
`not an aan client`). `-R` needs a network address; it does not apply to
`/dev/eia0`.

### `-R` and `-P` together

`-R` covers the network going away. It cannot cover the server going away:
if the server restarts, its sessions are gone, and the client is told
`server lost the session`. `mount -P` (Inferno's `styxpersist`) covers that
case: it dials a new connection, authenticates again and walks and opens
every fid again by name. The two combine:

```
mount -P -R -C aes_256_gcm -k default tcp!host!564 /n/remote
```

Network drops are then invisible, and a server restart costs what `-P` costs
(a file removed or renamed meanwhile cannot be reopened; a request that was
in flight returns `operation possibly not completed`).

`-P` alone is not enough on Wi-Fi: it only notices a connection that returns
an error, so a link that went quiet hangs it for minutes, and every request in
flight when the link broke fails.

## Limits

| | |
|---|---|
| client gives up | after 1 h of failed redials; the mount then fails as a plain one would (with `-P`, `styxpersist` starts over) |
| server keeps a detached session | 1 h, then its `export` ends |
| sessions per `styxlisten -R` | 16 |
| memory | the blocks not yet acknowledged, at most one keepalive period of traffic (acks also go out every 32 blocks) |

The timings are in `Aan->defaults()` (`appl/lib/aan.b`).

The link itself does not authenticate its frames. A session is named by 16
random bytes, and with `-C` anything injected into the stream breaks the SSL
records and ends the session, so a forged frame can cut a session but cannot
put data into it. Without `-C` (or with `-A`) the stream is as open as a plain
TCP mount.

## Kernel procs

Every Dis process blocked in a system call holds a kernel proc, and a mount
plus an `export` over TCP hold several at once (the export workers, the link's
readers, the mount driver). The table had 32 slots and a Sticky that serves
and mounts at the same time filled it ("no procs"). It now has 128, and processes blocked past that wait
their turn instead of stopping the machine ([`stability.md`](stability.md)).
The link itself holds two per session (one reader on the
network, one on the pipe) plus one shared timer process per program that
exits when nothing needs timing.

## Wire format

```
hello  (client)   "aan1" flag[1] id[16] rcvd[4]     flag 0 new session, 1 resume
reply  (server)   "aan1" status[1] rcvd[4]          0 ok, 1 unknown session, 2 busy
frame  (both)     len[4] seq[4] ack[4] data[len]
```

`seq` numbers the data blocks from 1, `ack` is how many blocks the sender has
received. A frame with no data is a keepalive; with no data and seq
`0xFFFFFFFF` it closes the session (sent when the program at that end closes
it, so the server's `export` ends at once on `unmount`). Integers are
big-endian.

## Tested in QEMU

`scripts/netdrop/run.py`, which also runs in CI, boots a Sticky image and runs
the client and the server on the same Sticky, with the link between them going
through a proxy on the host that can cut it: `black` keeps the sockets but
forwards nothing (a Wi-Fi link that went quiet), `down` resets every
connection and refuses new ones (no route).

```sh
. ./scripts/env.sh && ./scripts/netdrop/build.sh   # out/netdrop/flash.bin
python3 scripts/netdrop/run.py                      # about 5 minutes
```

Each case compares what was read with the local file, and the script exits
with 1 if one differs. One case refuses one kernel allocation in seven while
the link is made again: the session has to come back by itself. The last one
mounts and unmounts twelve times and counts the kernel processes.

Results of the first rounds, by hand:

| test | result |
|---|---|
| `-A`, link quiet for 25 s, `wc` started during the outage | both ends declare the link dead after 10 s, redials fail while it is quiet, link back 15 s later, `wc` finishes with the right count |
| `-A`, link reset and refused for 15 s while reading 183 KB | 6 redials refused, link back after 12 s, 1 block resent, total 183031 bytes, identical to the local files |
| `-C aes_256_gcm -k`, link quiet for 20 s during a read | link back after 10 s, read completes, no new authentication |
| `-C rc4_256 -k`, same | same |
| `-P -R -C aes_256_gcm -k`, server session lost | client told `server lost the session`, `styxpersist` dials again and authenticates, the next `cat` works |
| `unmount` | the client sends the close frame and the server's session ends at once |

## Not done

* A local cache of file data (Plan 9's `cfs`) so reads keep working while the
  link is down. With the link above, reads wait instead of failing, which
  is what most programs want.
* Ideas from 9P2000.L (server-side reconnection by `Tattach` with a session
  key) would need a server that knows them; `export` does not.
