# Settings: `/data/config` (attrdb)

The kernel keeps no state across a restart and reads no configuration file.
Every device takes its settings through its ctl file (`/dev/power`,
`/dev/epdctl`, `/net/ether0/clone`...), and that is all it knows. What the
next boot should apply is a setting kept by user space, in one
[attrdb(6)](../inferno-os/man/6/attrdb) file:

```
# /data/config: this Sticky's settings, attrdb(6) (docs/settings.md).
# sysinit applies them at boot by writing the ctl files.
power=saver
autosleep=300 sleepmode=xtal
scale=1
charge=off
sound=on
theme=purgatorio
timezone=/locale/America_Sao_Paulo
wallpaper=/lib/wallpapers/inferno.bit
stream=battery period=60 rec=on
stream=th period=5m rec=on
```

The same format as `/lib/ndb/local`: `attr=value` pairs, `#` comments, a
value with blanks or a `#` in quotes (`'...'`, `''` for a quote). The order
of the lines does not matter and every setting is optional: a missing one
keeps the kernel's default. It can be edited by hand, from the shell, or
from another machine that mounts the Sticky's `/data`.

## Who reads it

The kernel's first Dis module is `/dis/sysinit.dis`
(`appl/sticky/cmd/sysinit.b`). It:

1. creates `/data/lib/ndb/local` when it is missing (the per-unit network
   database that `/lib/ndb/local` reads first);
2. applies `/data/config` (`apply` in `lib/sysset`) by writing each setting to
   its ctl file;
3. binds `#i` (draw) on `/dev`. Binding it attaches the screen, and the scale
   can only change before that, so it comes after 2;
4. runs `/dis/wm/wmstart.dis`, or `/dis/sh.dis` on an image with no window
   system (the DevKitC).

A safe boot, after three crashes in a row ([health.md](health.md)), applies
none of it.

The boot log says `sysinit: /data/config applied`, or prints one line per
setting a ctl file refused.

| setting | written to | notes |
|---|---|---|
| `power=saver\|balanced\|performance` | `/dev/power`: `profile <p>` | skipped when `/dev/power` says `resetok=0` (the last boot ended in a crash, a watchdog, a brownout or a clock/power glitch), so a profile that does not hold on a unit cannot put it in a reset loop |
| `cpu=80\|160\|240` | `/dev/power`: `cpu <n>` | only the CPU; skipped like `power` |
| `autosleep=<s>\|off`, `sleepmode=…`, `sleepio=…`, `powerkey=…` | `/dev/power` | [light-sleep.md](light-sleep.md) |
| `scale=1\|2` | `/dev/epdctl`: `scale <n>` | before the screen is attached |
| `charge=on\|off` | `/dev/charge` | |
| `sound=on\|off` | `/dev/buttonsctl`: `sound <w>` | the buttons' release tick |
| `uartlog=on\|off` | `/dev/logctl`: `uart <w>` | the kernel log on the UART |
| `stream=<name> period=<p> rec=on\|off` | `/mnt/streams/ctl` | one entry per stream; `rec on` loads its history from `/data/streams/<name>` ([streams.md](streams.md)) |
| `ntp=<server>`, `ntpsync=<n>[smhd]\|boot\|off` | | read by `timesync` when it starts, not by sysinit: the NTP server (`pool.ntp.org`) and how often the clock is synced (`6h`); [timesync.md](timesync.md) |
| `timezone=/locale/<zone>` | `/tmp/timezone`, bound over `/locale/timezone` | before wm forks the namespace, so a later pick reaches every window |
| `theme=<name>` | `/dev/theme` | applied by `wm/wmstart` (Tk colours, before the first window) |
| `wallpaper=<path>` | | read by `wm/wm` |
| `sleepscreen=dark` | | read by `wm/power` at each sleep; none is the light sleep screen |

## Who writes it

`lib/sysset` (`module/sysset.m`) is the only writer: Virgil (its Clock tile
writes `ntpsync=`), the one-setting
commands (`power`, `charge`, `scale`, `sound`), `lib/theme` and
`lib/wallpaper` go through `set(attr, value)`. It rewrites the line that has
the attribute and keeps every other line, comments included, so a file edited
by hand keeps its shape. A new attribute goes at the end.

From the shell (Inferno's `sh` treats `=` specially, so quote the pair):

```
; cat /data/config
; echo 'uartlog=off' >> /data/config      # takes effect at the next boot
; echo uart off > /dev/logctl             # and now
```

## WiFi networks: `/data/wifinets`

The known networks are a separate attrdb file, created `0600`, so reading the
settings does not show a passphrase:

```
# /data/wifinets: known WiFi networks, attrdb(6), the most recent first
essid='Casa' psk='the passphrase'
essid=Lab psk='another one' auth=wpa3
essid='Café' psk=''
```

`psk=''` is an open network. `lib/wifinet` writes it after a join that worked
(Virgil, `wifi join`). The kernel never reads it: wmstart's autojoin picks the
strongest known network in range and writes it to the ctl, the same way a
machine that imports the Sticky's `/net` would:

```
; echo join 'Casa' 'the passphrase' > /net/ether0/clone
; echo essid Lab > /net/ether0/clone; echo key 'another one' > /net/ether0/clone
; echo wpa3 on > /net/ether0/clone; echo join > /net/ether0/clone
```

See [network.md](network.md).

## What stays a file of its own

Data, not settings: the to-do list (`/data/todo`), pictures
(`/data/wallpapers`), installed apps (`/data/apps`), logs (`/data/batlog`,
`/data/sleeplog`) and the recorded history of the streams
(`/data/streams/<name>`). What an installed service was given, a token for example, and whether
it starts at boot, is one `service=<name>` entry of `/data/config` ([`apps/README.md`](../apps/README.md#services)).
