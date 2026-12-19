# Apps

Apps are programs the Sticky does **not** carry in its system image.
Each one lives in a folder here, the apps workflow
([`.github/workflows/apps.yml`](../.github/workflows/apps.yml)) builds them
all into packages and publishes them with a catalog in the release tagged
`apps`, and Virgil installs them over the air: **Virgil → Apps → Get apps**.

## An app

```
apps/<name>/app          the description (below)
apps/<name>/*.b          its Limbo sources, when they are not in inferno-os/appl
```

`<name>` is the app's name: `a-z`, `0-9`, `-`, `_`, at most 32 characters.
The `app` file, one `key value` per line, `#` for comments:

```
version 1.0
run wm/snake                         # what to start: a module under /dis, and arguments
title Snake
desc Eat, grow, do not bite your tail
dis appl/wm/snake.b wm/snake.dis     # source -> path under the app's dis/
dis appl/lib/scoretable.b lib/scoretable.dis
```

A source that starts with `appl/` is under `inferno-os/appl`; any other is
in the app's own folder. Data files go at the top of the package, beside
`dis/`, and end up in the app's folder (`/n/sd/apps/<name>/` or
`/data/apps/<name>/`, below), which is the app's current directory when it
runs:

```
file board.txt board.txt             # from the app's folder
fetch https://github.com/someone/thing/releases/download/v1/weights.bin <sha256> weights.bin
```

`fetch` downloads a fixed upstream asset when the package is built and
refuses it unless its SHA-256 matches, so big binaries stay out of git. Carry only the modules the system does not
have: Tk, Tkclient, Rand, Daytime, Bufio and the rest of `/dis/lib` are
already there. The `run` module is started like any `wm` program, with
`init(ctxt: ref Draw->Context, argv: list of string)`.

Bump `version` when the app changes; the catalog also carries the
package's SHA-256, so Virgil offers *Update* whenever the bytes change.

## Packages and the catalog

[`scripts/mkapps.py`](../scripts/mkapps.py) compiles each `dis` line with
the same `limbo` as the image (built from `inferno-os/limbo`) and packs the
results as `dis/<path>` in `app-<name>.tar` (ustar, owner, mode and time
fixed: the same source gives the same bytes). `apps.txt` is the catalog,
one tab-separated line per app:

```
name  version  size  sha256  file  run  title  description
```

`file` is relative to the catalog's URL, or a whole `https://` URL.

```sh
./scripts/mkapps.py                 # all, into out/apps
./scripts/mkapps.py snake clock     # only these
```

The workflow runs on every push to `master` that touches `apps/`, and
publishes to `https://github.com/AndersonBargas/inferno-sticky/releases/download/apps/`.
That release is a pre-release on purpose: `releases/latest` must stay the
newest **system** release, which the updater reads.

## On the Sticky

* **Install**: Virgil downloads the package over HTTPS, checks its SHA-256
  against the catalog *before* writing anything, and unpacks it into the
  app's folder (`dis/` and an `app` file with what it installed):
  * `/n/sd/apps/<name>/` when a microSD card formatted for apps is in the
    slot (Virgil → Apps → microSD card formats one: an Inferno kfs, see
    [`docs/sd-buzzer.md`](../docs/sd-buzzer.md)). Packages up to 2 MB.
    A copy of the app left in `/data` is removed.
  * `/data/apps/<name>/` otherwise. `/data` is small: it is mirrored in
    RAM (`os/esp32s3/ramfs.c`), with at most 256 KB per file, 1 MB of data
    and 128 files and folders in all, shared with the Wi-Fi, keys and
    settings. Virgil refuses a package over 1 MB or a file over 256 KB
    there, and says the app needs a card. Keep small apps to tens of KB.
* **Open**: from the start menu's **apps ▸** (every installed app, by
  title, and *Get apps...* at the bottom, which opens the catalog), from
  the app's page in Virgil, or from the shell with `app <name>` (`app`
  alone lists them). The app runs in a namespace of
  its own, with its `dis/` bound **after** the system's `/dis`, directory
  by directory: it can add modules, never replace one. Its folder is the
  current directory, so it opens its data files by plain name.
* **Remove**: deletes the app's folder.
* An app runs with the same rights as everything else on the Sticky. Get
  apps only from catalogs you trust.

## Other catalogs

Besides the official catalog, Virgil reads every URL listed in
`/data/apps/sources`, one per line. Another repository can publish its own
`apps.txt` and packages (for example with a copy of the apps workflow) and
be added there:

```
; echo https://github.com/someone/sticky-apps/releases/download/apps/apps.txt >> /data/apps/sources
```

A catalog on a server with a private certificate needs its root in
`/data/lib/tls/ca.pem` (added to the Mozilla roots of `/lib/tls/ca.pem`).

## The first apps

Programs of Inferno's own `appl/wm` that were not in the image:
Minesweeper, Reversi, Connect Four, Snake, Blocks (`wm/tetris`), Clock and
Stopwatch.

Charon, the web browser ([`docs/charon.md`](../docs/charon.md)), left the
image for this catalog (300 KB of dis, so it fits in `/data`).

Written for the Sticky: Music ([`music/`](music/README.md)), an MP3
player that plays through the computer's speakers when the Sticky runs
under `cpu`.
