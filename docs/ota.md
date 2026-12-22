# Over-the-air updates (A/B slots)

The Sticky updates itself without a cable: it writes the new kernel and root
FS into a second slot of its flash, boots that slot on trial, and keeps it
only once the new system is confirmed. If the new system does not come up,
is never confirmed, or is cut off mid-trial, the next boot goes back to the
old slot. `/data` is a partition of its own and is never touched.

In keeping with Inferno, everything is a file:

| File | What it is |
|---|---|
| `/dev/ota` | status: the running kernel's version (`kernel: inferno <commit>`), both slots, the two `otadata` entries, the trial boot and what has been written |
| `/dev/otakernel` | the kernel of the slot that is **not** running; write `kernel.bin` here |
| `/dev/otarootfs` | the root FS of that slot; write `rootfs.img` here |
| `/dev/otactl` | commands: `commit [s]`, `confirm`, `rollback`, `cancel`, `check`, `reboot` |

The device is `#O` (`os/esp32s3/ota.c`), bound after `/dev` at boot.

## Flash layout

Everything stays below 16 MB (the 24-bit cache window, see `flash.c`).

| Partition | Offset | Size | |
|---|---|---|---|
| bootloader | `0x0` | | IDF second stage, built **with app rollback** (`scripts/mkbootloader.sh`) |
| table | `0x8000` | 4 KB | `partitions.csv` |
| `nvs` | `0x9000` | 16 KB | unused by the kernel (was 24 KB) |
| `otadata` | `0xD000` | 8 KB | two 32-byte entries, one per sector: which slot boots |
| `phy_init` | `0xF000` | 4 KB | |
| `ota_0` | `0x10000` | 3 MB | kernel of slot 0 |
| `ota_1` | `0x310000` | 3 MB | kernel of slot 1 |
| `rootfs0` | `0x610000` | 4 MB | root FS of slot 0 |
| `rootfs1` | `0xA10000` | 4 MB | root FS of slot 1 |
| `data` | `0xE10000` | 1.94 MB | `/data` (unchanged) |

Today the kernel is about 730 KB and the root FS about 1 MB, so both slots
have room for the WiFi blobs and a bigger `rootimg/`.

A slot is a **pair**: kernel `ota_N` mounts `rootfsN`. The root FS image only
works with the kernel built with it (`rootsel.c` checks the qid count and
sums compiled into the kernel), so the two always travel together. The
kernel finds its slot from the cache MMU: the bootloader mapped the DROM
page of the app it chose, and the partition holding that page is the running
one.

## From Virgil

**Virgil → Updates** does all of this over HTTPS, with nothing typed
(`module/sysupdate.m`, `appl/sticky/lib/sysupdate.b`):

1. opening the page reads `manifest.json` of the newest release
   (`https://github.com/AndersonBargas/inferno-sticky/releases/latest/download/`,
   docs/release.md) and compares its commit with the running kernel's
   (`kernel: inferno <commit>` in `/dev/ota`). Every green merge into
   `master` is a release (docs/release.md), so a different commit means
   there is a newer system;
2. **Install** streams `kernel.bin` into `/dev/otakernel` and `rootfs.img`
   into `/dev/otarootfs` straight from the download (the header shows
   *Downloading system 35%*), checks both SHA-256 sums against the
   manifest, then `commit`s; the parts are fetched from the release's own
   tag, so a release cut mid-download cannot mix two versions;
3. **Restart now** boots the new slot on trial. `lib/wmsetup` starts
   `wm/virgil trial` at every boot; on a trial boot it opens the Updates
   page with **Keep this version** (`confirm`) and **Go back**
   (`rollback`); otherwise it quits at once. Unconfirmed, the trial ends
   as in the table below.

The release name shown (`v0.2.0`) comes from `/data/release`, written at
the commit, and is shown only while its commit is the running one.

The TLS is the system's one client (`/dis/lib/cftls.dis`, shared with
Charon and cftunnel) with the Mozilla roots of `/lib/tls/ca.pem`; GitHub
answers with a redirect to `release-assets.githubusercontent.com`, which
`lib/https` follows. Two optional files serve a mirror or a fork:
`/data/lib/updates` (another URL for `manifest.json` and the parts) and
`/data/lib/tls/ca.pem` (more roots, for a server with a private CA).

Without an IP address the page says *No network* at once. A server that
does not answer (DNS, connect, TLS and headers) is given up after 20 s, a
download that sends nothing for 30 s is cut, and **Back** stops a check
or a catalog read while it waits; an update or an app being written runs
to its end, within those limits.

Measured in QEMU (`QEMUETH=1`, a local TLS 1.3 server shaped like GitHub,
with the redirect): checking takes a few seconds; downloading and writing
3 MB (kernel 856 KB, root FS 2.2 MB) took 57 s, then the trial boot,
**Keep this version**, and a second update from that version; **Go back**
returned to the slot before.

Only the A/B table is supported. A unit still on the old one-slot layout
needs a full install by cable (`./scripts/flash.sh`, which erases `/data`).

## Updating by hand

From any 9P server: another Inferno, the host in QEMU, or the small
read-only server in `scripts/serve9p.py`:

```sh
# on the host, in the directory with the new kernel.bin and rootfs.img
./scripts/serve9p.py -v out/ota            # 0.0.0.0:5640, read-only, no auth
```

```
; mount -A tcp!192.168.0.10!5640 /n/host   # or 9P over the serial, docs/9p-serial.md
; cat /n/host/kernel.bin >/dev/otakernel
; cat /n/host/rootfs.img >/dev/otarootfs
; echo commit >/dev/otactl
ota: slot 1 ok: kernel 748336 bytes, rootfs 1042592 bytes; o proximo boot vai para o slot 1 em teste
; echo reboot >/dev/otactl
...
ota: rodando o slot 1 (ota_1 0x310000, rootfs1 0xa10000) em teste
ota: boot em teste; confirme em 600 s (echo confirm >/dev/otactl) ou ele volta para o slot 0
; echo confirm >/dev/otactl
ota: slot 1 confirmado
```

* The images must be written in order, from the start (`cat` does that).
  Sectors are erased just ahead of the data, so only what the image needs
  is erased.
* `commit` reads both images back from the flash and checks them before it
  touches `otadata`: the kernel's ESP image format, chip id, `esp_app_desc`,
  XOR checksum and appended SHA-256; the root FS's `RFS1` header and the
  sum of its data. A bad or partial image is refused with the reason.
* `commit 300` sets the trial deadline in seconds (default 600, at most
  3600); `commit 0` means no deadline.
* `cancel` undoes a commit that has not booted yet.
* `check` runs the same checks on the other slot without changing anything.
* `cat /dev/otakernel` and `cat /dev/otarootfs` read the other slot back.

## The trial boot and rollback

The IDF bootloader does the switching, exactly as in ESP-IDF: each
`otadata` entry has a sequence number, a state and a CRC, and the bootloader
boots the slot of the valid entry with the highest sequence. `commit`
writes a new entry for the other slot in state `NEW`, always into the sector
that does **not** hold the active entry, so a power cut mid-write leaves the
old entry intact. The bootloader turns `NEW` into `PENDING_VERIFY` when it
boots it, and if the entry is still `PENDING_VERIFY` at the next boot it
marks it `ABORTED` and boots the other slot.

The CRC of an entry covers only its sequence number, so the kernel never
leaves an entry valid while it changes it: the CRC is put to zero before the
erase and written last. The bootloader is not as careful with `NEW` →
`PENDING_VERIFY` → `ABORTED`: a power cut inside one of its writes can leave a
valid entry with a state that means nothing, which it would boot for good. The
kernel sees that at boot, drops the entry and goes back to the other slot.
`cancel`, and writing over a slot already committed, drop the entry of the
commit and never touch the one of the running slot.

So a trial ends in one of these ways:

| What happens | Result |
|---|---|
| `echo confirm >/dev/otactl` | the entry becomes `VALID`; the new slot stays |
| no confirm before the deadline | a kproc reboots; the bootloader goes back |
| power cut or reset during the trial | the bootloader goes back at the next boot |
| crash or hang seen by the kernel | the kernel records it and resets at once ([health.md](health.md)); the bootloader goes back |
| the kernel hangs before `main` | the bootloader's RTC watchdog (9 s) resets it; the bootloader goes back |
| anything else that hangs later in the trial | the RTC watchdog, armed for the deadline plus 2 min, resets it |
| the root FS is not the one built with the kernel | the kernel marks the slot `INVALID` and reboots at once |
| `echo rollback >/dev/otactl` | marks the trial slot `INVALID` and reboots into the old one |

Outside a trial, `rollback` switches to the other slot if both of its images
check out (for example to go back to the previous version after confirming
the new one).

While a trial is running the other slot is the way back, so writing
`/dev/otakernel` or `/dev/otarootfs` and `commit` are refused until the
trial is confirmed.

## Updating by cable

The bootloader and the partition table are never written over the air (a bad
write there has no way back). A cable update that keeps `/data`:

```sh
./scripts/mkbootloader.sh                 # the bootloader with rollback
cd inferno-os/os/reterminal-sticky && make rootfs && make image && cd -
./scripts/mkflash.sh
KEEPDATA=1 ./scripts/flash.sh out/flash-inferno-rootfs.bin /dev/cu.usbmodemXXXX
```

`KEEPDATA=1` writes `0x0..0xE10000` and leaves the `data` partition alone.
The unit boots slot 0 with blank `otadata`; the bootloader writes the first
entry by itself. The same command is the recovery path if both slots ever
end up bad.

An old bootloader (built before `mkbootloader.sh` enabled rollback) still
boots the A/B table, but never moves an entry out of `NEW`; the kernel
notices and says so on the console (`o bootloader nao tem rollback`). The
deadline reboot then has nothing to go back to, so flash the new bootloader.

## Power loss tests

- `scripts/test-ota.sh`: `ota.c` on the host over a simulated flash that loses
  power in every program and erase command, of the kernel and of a model of the
  bootloader, in every step of an update, from either slot. What boots has to
  be a whole system, the new one only on trial until it is confirmed, `/data`
  the same, and the next update has to work.
- `scripts/powerloss-qemu.py ota`: the kernel and the bootloader in QEMU, killed
  while the slot is written, checked, committed, cancelled, tried, confirmed and
  rolled back.

Both run in CI. Neither is a real chip losing power.

## Measured in QEMU

`make image INITMOD=/dis/sh.dis QEMUETH=1`, network through slirp, host
files from `scripts/serve9p.py`:

| Step | Time |
|---|---|
| `cat kernel.bin >/dev/otakernel` (748 KB) | 12-17 s |
| `cat rootfs.img >/dev/otarootfs` (1 MB) | 17-21 s |
| `commit` (read back and check both) | 7-12 s |

Tested paths: update and confirm; no confirm before the deadline (back to
slot 0, entry `ABORTED`); `cancel`; kernel and root FS from different
builds (entry `INVALID`, back at once); writing and `commit` refused during
a trial; `rollback` during a trial; power cut during a trial (QEMU killed
and restarted, back to slot 0); `rollback` outside a trial; `/data`
preserved across all of it.

The flash commands used to print a byte or two each on the console (the
`w`/`p`/`<1236 4>` markers of the `/data` debugging rounds). An image is
tens of thousands of commands, and at 115200 baud the markers alone made a
write take 108 s instead of 15 s; the OTA writes run with them off.
