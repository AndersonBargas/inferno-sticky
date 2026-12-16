# Authentication, factotum and ndb

The Sticky image carries Inferno's security stack: the `Keyring`, `IPints`
and `Crypt` modules, the `#D` SSL device (`devssl`), the `auth/*` commands,
`factotum` and the `ndb` attribute database. With them two Inferno nodes can
mount each other with mutual authentication (certificates signed by a common
signer) and an encrypted channel, over the USB-C serial line today and over IP
once the network stack lands.

## What is in the image

| piece | where | notes |
|---|---|---|
| `Keyring`, `IPints`, `Crypt` | `libinterp/keyring.c`, `ipint.c`, `crypt.c` | built with `KEYRING=1` (the default) |
| `#D` (`devssl`) | `os/port/devssl.c` | AES-256-GCM (`aes_256_gcm`), RC4, DES, IDEA and the SHA1/MD5 MACs; `pushssl` for `mount -C` |
| `libsec`, `libmp`, `libkeyring` | linked as archives | `SMALLPRIMES1K` keeps libsec's small-prime table at 1000 entries |
| `/dev/random` | `os/esp32s3/random.c` | the hardware RNG mixed with the cycle counter; feeds `genrandom` |
| `#d` on `/fd` | bound at boot | `auth/mkauthinfo` and `getauthinfo` write to `/fd/1` |
| `auth/*` | `/dis/auth` | `createsignerkey`, `mkauthinfo`, `signer`, `logind`, `keyfs`, `keysrv`, `changelogin`, `passwd`, `getpk`, `rsagen`, `dsagen` |
| `factotum` | `/dis/auth/factotum.dis` | serves `/mnt/factotum`; `feedkey`, `rpc` and the `pass`, `p9any`, `infauth`, `rsa`, `authquery` protocols |
| `getauthinfo`, `listen`, `styxlisten` | `/dis` | `styxlisten` is useful once there is IP |
| `ndb/query`, `ndb/mkhash` | `/dis/ndb` | read `/lib/ndb/local` (and `/data/lib/ndb/local` first) |
| `export -k keyfile [-C alg]` | `/dis/export.dis` | the Sticky's `export` authenticates its client before serving |

Cost: about 71 KB of flash and 33 KB of DRAM. `make KEYRING=0 image` builds
without any of it (and the `auth` programs then fail to load `Keyring`).

`ndb/cs`, `ndb/dns` and the registry need the IP stack and are not in the
image yet.

## Where keys live

The root FS is read-only. Before the first use, give `/usr` (per-user key
files, `/usr/<user>/keyring/`) and `/keydb` (a signer's key) a writable home.
On `/data` they survive a reboot, on `/tmp` they do not:

```
mkdir -p /data/usr/inferno/keyring /data/keydb
bind -c /data/usr /usr
bind -c /data/keydb /keydb
```

The Sticky's user is `inferno` (`cat /dev/user`). A key file named without a
path (`-k default`) means `/usr/inferno/keyring/default`.

When replacing a key file on `/data`, remove the old one first
(`rm /usr/inferno/keyring/default`): writing a shorter file over a longer one
leaves the old tail behind.

## Example: authenticated mount between the Sticky and a host

Two nodes: the Sticky and a hosted Inferno (`emu`) on the computer at the
other end of the USB-C cable. Both need a certificate signed by the same
signer. Here the signer is the host.

### 1. The signer issues the certificates (host, in emu)

```
auth/createsignerkey hostsigner
auth/mkauthinfo -k key=/keydb/signerkey root > /usr/root/keyring/default
auth/mkauthinfo -k key=/keydb/signerkey inferno > /tmp/share/sticky.key
```

`createsignerkey` writes the signer's key to `/keydb/signerkey`;
`mkauthinfo` makes a key pair for a user and signs it. The second line is the
host's own certificate (`root` is the host user here: use what `cat /dev/user`
prints), the third the Sticky's (user `inferno`). The Sticky can
also be the signer: `auth/createsignerkey -b 512 sticky` there takes a few
seconds (512-bit keys; the default 1024 bits works too, only slower).

### 2. Hand the Sticky its certificate

The first transfer has no certificate to authenticate with, so it is a plain
(`-A`) mount over the cable, done once. On the host, export the directory and
bridge the TCP port to the serial line:

```
# host, in emu
styxlisten -A 'tcp!*!5640' export /tmp/share
```

On the Sticky (from the on-glass console, or type it in the serial monitor and
then close the monitor):

```
mount -A /dev/eia0 /n/remote
cat /n/remote/sticky.key > /usr/inferno/keyring/default
unmount /n/remote
```

and, after the Sticky's command is running, on the host:

```sh
socat /dev/ttyACM0,raw,echo=0,b115200 TCP:localhost:5640   # Linux
socat /dev/cu.usbmodemXXXX,raw,echo=0,b115200 TCP:localhost:5640   # macOS
```

Copying the key file to a microSD card, or writing it from `emu` with a
separate 9P session, does the same job.

### 3. The Sticky mounts the host, authenticated and encrypted

```
# host, in emu
styxlisten -k default 'tcp!*!5641' export /tmp/share
```

```
# Sticky
mount -C rc4_256 -k default /dev/eia0 /n/remote
cat /n/remote/hello
```

then start `socat` towards port 5641 as above. Both sides check that the other
side's certificate was signed by the same signer, agree on a secret
(Diffie-Hellman) and push SSL with RC4-256 on the line: none of the file
traffic travels in clear. A certificate from another signer is refused:

```
mount: authentication failed: pk doesn't match certificate
```

Without `-C` the channel is authenticated but not encrypted (`-C none`).
`-C 'rc4_256 sha1'` adds a MAC.

**Prefer `-C aes_256_gcm`** between two Stickies, or with an InferNode host:
AES-256 in Galois/Counter Mode seals each record and authenticates it, so it
needs no separate MAC (and takes none: `aes_256_gcm sha1` is refused). The
record format, the key derivation (HKDF-SHA-384 from each direction's secret)
and the per-direction secrets (`ssl->secrets`, HMAC-SHA-384 of the shared
secret with a label for each direction) are InferNode's (not yet tried against an
InferNode host, whose certificate format may differ). A stock Inferno `emu` does not have it; use `rc4_256` with that.
`ssltest` runs both ends over a pipe on the Sticky itself and reports the rate
(`ssltest`, `ssltest -a rc4_256`, `ssltest -n 200000`).

### 4. The host mounts the Sticky, authenticated

```
# Sticky
export -k default / /dev/eia0 &
```

```sh
# host
socat TCP-LISTEN:5650,reuseaddr /dev/ttyACM0,raw,echo=0,b115200
```

```
# host, in emu
mount -C rc4_256 -k default 'tcp!127.0.0.1!5650' /n/sticky
ls /n/sticky/dev
cat /n/sticky/lib/ndb/local
```

`export -k` takes the server's side of the same protocol: it accepts the
algorithms in `#D/clone`'s `encalgs` and `hashalgs` (or only those given with
`-C`), prints `export: client authenticated as <user>` on its standard error and
then serves the namespace as the authenticated user.

### Over IP

With the IP stack up (see [`network.md`](network.md)), the same commands take a
network address in place of `/dev/eia0`, and the ordering caveat below does not
apply:

```
# host, in emu
styxlisten -k default 'tcp!*!5661' export /tmp/share
```

```
# Sticky
mount -C rc4_256 -k default tcp!10.0.2.2!5661 /n/remote
```

(`10.0.2.2` is the host as QEMU's user network shows it.) On Wi-Fi, add `-R`
to both (`styxlisten -R -k ...`, `mount -R -C ...`): the encrypted mount then
survives the link dropping, see [`9p-resilient.md`](9p-resilient.md). `ndb/cs`, `ndb/dns`
and the registry are not in the image yet, so use numeric addresses.

### Order matters on the serial line

Until a program opens `/dev/eia0`, bytes arriving on UART0 go to the console
(and are echoed). Start the Sticky's `mount` or `export` before the host side
starts talking, or the first protocol bytes end up in the shell.

Steps 2 to 4 were verified in QEMU with a hosted `emu` on the other end of the
serial line (the Sticky's UART on a TCP socket in place of `socat`), and the
IP variant on QEMU's `open_eth` card.

## factotum

```
auth/factotum
echo 'key proto=pass dom=sticky user=anderson !password=s3cr3t' > /mnt/factotum/ctl
cat /mnt/factotum/ctl
```

prints `key proto=pass dom=sticky user=anderson !password?` (secret
attributes stay hidden). Programs that use `factotum` (`auth9`, the `p9any`
and `infauth` protocols) find their keys there instead of in key files.

## ndb

`/lib/ndb/local` is the Sticky's attribute database. It lists
`/data/lib/ndb/local` first, so local changes go there (the root FS is
read-only), and then `/lib/ndb/inferno` (Inferno's port assignments) and
`/lib/ndb/common`.

```
ndb/query sys sticky            # sys=sticky dom=sticky
ndb/query sys signer dom        # signer
ndb/query tcp styx port         # 6666
```

`ndb/query attr value [rattr]` prints the matching entry, or only the `rattr`
attribute of it.
