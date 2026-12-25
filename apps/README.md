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

## Services

A service is a package that runs in the background instead of opening a
window: a tunnel, a server, a bridge. Beside its `app` file (which then has
no `run` line) it has a `service.json`, which says how it runs and what the
user has to set:

```json
{
	"run": "cftunnel -t $token inferno_wm",
	"start": "manual",
	"after": "net",
	"status": "/tmp/cftunnel",
	"fields": [
		{
			"name": "Token",
			"label": "Tunnel token",
			"type": "string",
			"secret": true,
			"regex": "^eyJ[A-Za-z0-9+/=_-]+$",
			"required": true
		}
	]
}
```

* `run` is the command: a module under `/dis` and its arguments. A word
  `$key` becomes the value of that field; a `[group]` is left out when a
  field in it is not set.
* `start` is `manual` or `auto`: what a fresh install does at boot, until
  the user chooses. `after: "net"` waits for an IP address at boot, and
  before it is started again.
* `restart: "failure"` has a service that fails
  [started again](#a-service-that-fails). Without it, it stays stopped.
* `status` names a file the service writes while it runs, one short fact
  per line; Virgil shows the lines on the service's page (a `pid N` line is
  left out).
* `fields` are the settings. Each has a `name`; its key, in `run` and in the
  configuration, is the name in lower case (`Token` is `$token`). `label` is
  what Virgil shows (the name when absent), `type` is `string`, `secret`
  hides what is typed, `regex` is what a value has to match, and a
  `required` field has to be set before the service starts. Virgil builds
  the service's page from this list: one row per field, and a page with an
  entry and the keyboard to set it. Nothing in Virgil knows any one service.

`mkapps.py` checks the file (the regexes compile, every `$key` in `run` is a
field) and packs it at the top of the package; the package's `run` opens the
service's page (`wm/virgil svc <name>`), so the start menu and *Apps → Open*
lead there.

On the Sticky ([`module/services.m`](../inferno-os/module/services.m),
`/dis/lib/services.dis`):

* **Virgil → Services** lists the installed services, running or not. A
  service's page has *Start* / *Stop*, *Start at boot*, its fields and
  *Package* (version, update, remove). *Get services* is the catalog.
* What the user set is in `/data/config`, the system's attribute file, one
  entry per service: `service=cftunnel token=eyJ... start=auto`. The entry
  is the service's own, so two services may both have a `token`. It is
  apart from the package: an update, a reinstall or *Remove* keeps it.
* `service` is the same from a shell: `service` (list), `service start|stop|
  restart|status <name>`, `service auto|manual <name>`, `service set <name>
  <key> [value]` (checked against the field's `regex` like in Virgil).
* At boot `wm/wmstart` runs `service boot`: every service set to start at
  boot is started, those with `after net` once an interface has an address.
* A service runs like an app: a namespace of its own with its `dis/` after
  the system's `/dis`, its folder as the current directory, and a process
  group of its own, which *Stop* kills (its id is in `/tmp/svc/<name>`).

### A service that fails

With `"restart": "failure"` a second process, its keeper (`keep`, in
[`lib/services.b`](../inferno-os/appl/sticky/lib/services.b)), waits for the
service's end in `/prog/n/wait`. It uses no CPU while the service runs.

| The service | Then |
|---|---|
| ends by an exception, `raise "fail:..."` included | what is left of its process group is killed, and it is started again after 5 s, then 10, 20, 40 and 80 s. The next failure is the last: it is given up |
| fails after running for 10 minutes or more | the same, counted from the first |
| returns from its `init`, or uses `exit` | it has finished, and stays so |
| is stopped (*Stop*, `service stop`), also while it waits | it stays stopped |
| is killed from a shell (`kill`) | the same: somebody meant it |

Each failure, and giving up, is a line on the kernel's console
(`service: cftunnel: error: again in 5 s (1 of 5)`). `service` lists a service
as `running`, `waiting` (to be started again), `failed` (given up) or
`stopped`, and `service status <name>` says why it failed. In Virgil one that
waits counts as running, with the reason on its page, so *Stop* is there. One
given up shows as stopped, and *Start* begins again with all its tries.
It is started with the package and the settings of that moment, so a wrong
setting can be put right while it waits.

Only the service's first process counts. When another one of it dies of an
exception, that one stays `broken` in `ps` and the service goes on. A service
that cannot do without its other processes asks to be told, before it makes
them: `exceptions notifyleader` written to `/prog/<pid>/ctl`
([prog(3)](https://www.inferno-os.org/inferno/man/3/prog.html)). The exception
then ends its first process too. So does a `kill` of any of them, so it is not
for a service that kills its own helpers.

`scripts/svctest-qemu.py` tests all this in QEMU.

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
    (some 900 KB in practice, see [`docs/datafs.md`](../docs/datafs.md))
    and 128 files and folders in all, shared with the Wi-Fi, keys and
    settings. Virgil refuses a package over 1 MB or a file over 256 KB
    there, and says the app needs a card. Keep small apps to tens of KB.

  Reinstalling or updating writes the new version beside the old one, in
  `<name>.new`, and swaps them only when it is whole
  (`appl/sticky/lib/appswap.b`). A power loss leaves the old version or the
  new one, never a mixture; the next boot finishes the swap or throws the
  unfinished copy away. So for a moment both versions have to fit. If they
  do not, the installed one stays and Virgil says to remove it first.
* **Open**: from the start menu's **apps ▸** (every installed app, by
  title, and *Get apps...* at the bottom, which opens the catalog), from
  the app's page in Virgil, or from the shell with `app <name>` (`app`
  alone lists them). The app runs in a namespace of
  its own, with its `dis/` bound **after** the system's `/dis`, directory
  by directory: it can add modules, never replace one. Its folder is the
  current directory, so it opens its data files by plain name.
* **Remove**: deletes the app's folder. If the power goes in the middle, the
  next boot deletes the rest.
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

cftunnel, the Cloudflare Tunnel client
([`docs/cftunnel.md`](../docs/cftunnel.md)), left it too, as the first
service.

Written for the Sticky: Music ([`music/`](music/README.md)), an MP3
player that plays through the computer's speakers when the Sticky runs
under `cpu`.
