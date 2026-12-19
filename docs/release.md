# Releases and the web flasher

A release is the Sticky image built from source by
[`.github/workflows/release.yml`](../.github/workflows/release.yml), cut into
the files a flasher needs by [`scripts/mkrelease.py`](../scripts/mkrelease.py).
The web flasher at <https://andersonbargas.com/infernoos/> writes those files
from the browser (Web Serial, esptool-js); `esptool` on the command line can
write the same image.

## Every merge is a release

Each push to `master` whose [`ci`](../.github/workflows/ci.yml) run
passes (build, regenerated files, reproducible kernel, both QEMU smoke tests)
is released by itself: the release workflow starts when `ci` finishes green,
builds the Sticky at the commit `ci` tested and publishes it as the
**latest** release, so the updater in Virgil and the web flasher see it at
once. A red or cancelled `ci` releases nothing.

The tag is `vMAJOR.MINOR.N`: [`VERSION`](../VERSION) holds `MAJOR.MINOR`
and [`scripts/nextversion.sh`](../scripts/nextversion.sh) picks `N`, one past
the highest `vMAJOR.MINOR.*` tag (`0` if there is none). So merges go
`v0.2.0`, `v0.2.1`, `v0.2.2`, ... and a pull request that changes `VERSION`
to `0.3` makes its merge `v0.3.0`. The workflow creates the tag together with
the release, at the tested commit.

Releases go one at a time, so two merges can not take the same number. If
`master` has already moved on when a run starts, it leaves the release to
the newer commit's own run (that commit holds the older one's changes); a
commit that already carries a `v` tag is not released again. The notes list
the pull requests since the previous release.

## Cutting a release by hand

```sh
git tag v0.1.0 && git push origin v0.1.0
```

A pushed tag builds the Sticky at the tag with ESP-IDF v5.5.6 (the same
install and cache as `ci.yml`), checks that the regenerated files match the
committed ones, runs `mkrelease.py` and publishes release `v0.1.0`. From the
Actions tab, *Run workflow* does the same for a tag that already exists, with
two options: other make flags for the image, and *pre-release*.

The image is built with the delivery flags of the README plus the radio:

```
EPDPARTIAL=1 WIFI=3 WIFIPHY=1 LATEINIT=1 BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1
```

The flags used go into the release notes and into `manifest.json`.

If the repository has a `NETLIFY_BUILD_HOOK` secret (a build hook of the
site on Netlify), the workflow calls it at the end, so the site picks up the
new release by itself. Without it, trigger a deploy of the site by hand.

## What a release carries

| File | What it is |
|---|---|
| `boot.bin` | `flash.bin[0x0 : 0x10000]`: the IDF bootloader (size field already rewritten to 16 MB by `merge_bin`), the partition table at `0x8000`, and `nvs`/`otadata`/`phy_init` erased |
| `kernel.bin` | the kernel, written at `ota_0` (`0x10000`) |
| `rootfs.img` | the root FS, written at `rootfs0` (`0x610000`) |
| `inferno-sticky-flash.bin` | the whole 16 MB `flash.bin` of `mkflash.sh` |
| `manifest.json` | version, commit, flags, and the offset, size and SHA-256 of every part |
| `SHA256SUMS` | |

The names do not carry the version, so
`https://github.com/AndersonBargas/inferno-sticky/releases/latest/download/manifest.json`
always names the newest full release.

## Install and update

Both put the parts on a buffer of `0xFF` and write it from `0x0`, so neither
depends on what was in the flash before:

| | Buffer | Same bytes as | `/data` |
|---|---|---|---|
| **Install** | `0x0 .. 0x1000000` (16 MB) | `./scripts/flash.sh` | erased |
| **Update** | `0x0 .. 0xE10000` | `KEEPDATA=1 ./scripts/flash.sh` | kept: WiFi, tunnel token, keys, settings |

An update by cable rewrites the bootloader, the table, both slots and a blank
`otadata`: the unit boots slot 0 with the new system.
Only the A/B table is supported: a unit on the old one-slot table needs a
full **Install** (erases `/data`). It is also the way back
for a unit whose two slots are bad. Updates over the air (`/dev/otakernel`,
[`ota.md`](ota.md)) take `kernel.bin` and `rootfs.img` from the same release.

`mkrelease.py` rebuilds both buffers from the three parts and refuses to
write the release unless they equal `flash.bin` and its first `0xE10000`
bytes, so the flasher can not drift from `mkflash.sh`.

## With esptool

```sh
# install (erases /data)
esptool.py --chip esp32s3 --baud 921600 write_flash --flash_mode dio --flash_size 16MB 0x0 inferno-sticky-flash.bin

# update (keeps /data)
head -c $((0xE10000)) inferno-sticky-flash.bin > update.bin
esptool.py --chip esp32s3 --baud 921600 write_flash --flash_mode dio --flash_size 16MB 0x0 update.bin
```
