# The window system is home

The Sticky boots straight into the window manager. There is no text
console under it any more: the `vt` (the glass console that used to be the
init and handed the screen to `wm`) is gone, and so is the toolbar's
**Exit**. Everything the console gave you now lives inside `wm`:

| Before (vt) | Now (wm) |
|---|---|
| the boot landed on a 66×17 text console | the boot lands on the desktop with the toolbar |
| pt-BR keyboard drawn by the vt | `wm/keyboard`, an on-screen keyboard for every window |
| the ruler: clock, battery, status icons | the **tray** at the right end of the toolbar |
| `settings` (text menu) and `wm/settings` | `wm/virgil`, the control panel |
| `wm` typed in the vt, **Exit** to come back | nothing to come back to: the wm is the init |

The UART keeps working as a keyboard: what you type on it goes to the
window that has the focus (open a **shell** from the menu first), and the
kernel's log keeps going to it as before. `make image INITMOD=/dis/sh.dis`
still gives a UART-only shell.

## Boot

The kernel's first module is `/dis/sysinit.dis` (`INITMOD`,
`os/esp32s3/main.c`). It applies the settings of `/data/config` by writing
the ctl files, the screen scale (before the screen is attached) and the
time zone among them ([settings.md](settings.md)), binds `#i` and runs
`/dis/wm/wmstart.dis`, which

1. applies the theme (`theme=`, see [Themes](#themes)): the Tk colours go
   to `/dev/theme` before the first toplevel exists;
2. when there is a network card (`/net/ether0`: the WiFi station, or QEMU's
   ethernet), starts `ndb/dns` and `ndb/cs` and brings the address up with
   `ip/dhcp -r -m /net/ipifc/0` in the background (see [Network](#network)),
   and a WiFi radio joins the strongest known network in range;
3. runs `wm` with `wm/toolbar` as its first client.

Everything before `wm` happens in the namespace `wm` and every window
inherit, before `wm` forks it: that is why the time zone bind and the files
dns and cs bind into `/net` reach a shell or Charon opened from the menu.

## The toolbar

```
+----+--------------------------------------+-----+----------------------+
| ⌂  | task buttons                          | ⌨  | ☁ ▭ ♪ ◔ ▮▮▮▮ 78%  14:32 |
+----+--------------------------------------+-----+----------------------+
start                                        keyboard  tray
```

* **Start menu**: apps ▸, kill, shell, tasks, acme, memory, virgil,
  about, in 25 px rows (a finger's height rather than the font's; the eight
  rows end at the bar, so the menu never covers the start button).
  **apps ▸** opens a second list beside it with
  the apps installed from Virgil's catalog (`apps/README.md`) and *Get
  apps...*, eight to a column (`-columnbreak` of the Tk menu, menu(9));
  the toolbar remakes it when `/data/apps` or `/n/sd/apps`
  changed, checked at each press on the bar. **kill** works like rio's
  Delete: the bar says *Tap to kill* beside a **Cancel** button, and the next
  tap on a window ends the program that owns it, even one stuck in a loop (the wm
  writes `killgrp` to the pid its tkclient/wmclient reported). A tap on
  Cancel, anywhere else on the bar or on the desktop gives up. kill is
  the second row, far from the start button, so a finger does
  not land on it by accident. The bar itself, and anything in the
  wm's or the bar's process group, is never killed; such a window is only
  asked to `exit`.
* **Log**: the first task button, as in the stock Inferno toolbar. The
  window is part of the bar: it is made at boot, hidden, and never ends
  (its close button, and kill, only hide it again). It shows what
  programs print on `/chan/wmstdout` and `/chan/wmstderr` (a line on
  stderr brings it up by itself) and the kernel console too: the same
  lines as the UART with their timestamps, read from `/dev/log` (the
  16 KB ring of `os/esp32s3/klog.c`, which already leaves out the epd
  refresh reports so the Log cannot feed itself).
* **Keyboard button** (⌨): shows or hides the on-screen keyboard. A target of its own, 48 px wide and the bar's full height, ruled off on both sides, and run on the finger's release: a Tk button fires only when press and release both land on it, and the panel's release drifts.
* **Tray**: the clock and the battery always; the other icons only when
  the thing they stand for is there or on, so the bar stays quiet:

  | Icon | Shown when | Read from |
  |---|---|---|
  | Wi-Fi, four rising bars, 1–4 filled | there is a network card (all hollow: link down) | `/net/ether0/ifstats` |
  | speaker | the sound tick is on | `/dev/buttonsinfo` |
  | microSD | a card is up | `/dev/sd0ctl` |
  | cloud (outline: connecting) | `cftunnel` runs | `/tmp/cftunnel` |
  | battery gauge + %, a bolt beside it | there is a fuel gauge (bolt: charging) | `/dev/battery` |
  | `14:32` | always (`--:--` before the clock is set) | `/dev/time`, in the zone picked in Virgil |

  A tap anywhere on the tray opens Virgil. The tray is one Tk image drawn
  through a 1-bit mask, so it takes the bar's colour in every theme, and it
  is redrawn (one e-ink update) only when what it shows changed: the clock
  once a minute, the rest when a value crosses what its icon can show (the
  Wi-Fi bars have a 3 dB hysteresis). Bluetooth has no icon until there is
  a stack.

The clock and the tray are part of the toolbar, not programs of their own:
a separate window would cost its own refreshes, and the design puts the
status inside the bar (`docs/ux-design.md` §3.2).

## The on-screen keyboard

`wm/keyboard` docks at the bottom of the screen and covers the bar:

* it tells the wm `dock 112` (the height in logical px); the wm shrinks
  every maximised window to the space above it and keeps the keyboard on
  top of whatever comes to the front; when the keyboard leaves (`dock 0`,
  or the program ends) the windows grow back;
* a window that is not maximised makes room too, when it has the focus and
  the keyboard would cover its end: it moves up, and what still does not
  fit is cut from its height. It goes back to its place and size when the
  keyboard leaves, unless it was moved meanwhile. The shell scrolls to
  keep the prompt in sight;
* when any program ends, the wm moves its windows off the screen at once.
  Its images are only freed when the collector sweeps them (a toplevel is
  a cycle), which with the idle GC can take a minute; until then the
  keyboard's window stayed on top, a white band over the bar and over the
  window that had grown;
* a tap on it never takes the keyboard focus: the key goes, through the
  wm's `key` request, to the window you were typing into;
* the ⌨↓ key, the toolbar button, or `echo toggle > /chan/keyboard` hides
  it (the program ends);
* it also goes when the last window that takes text closes, by its X or
  because the program ended. It stays while another such window is on the screen, and that
  window gets the focus. Minimised windows do not count: the Log is always
  one of them, and their buttons are on the bar, under the keyboard.
  "Takes text" is any program that asks the wm for the keyboard, which
  includes games such as Chess; Memory and About do not. Minimising the
  last window leaves the keyboard up, and so does opening it with no
  window at all.

Four pages on the same grid; the bottom row never moves (page key, Ctrl,
comma, space, full stop, a second page key, hide):

```
abc    q w e r t y u i o p        ?123   1 2 3 4 5 6 7 8 9 0
       a s d f g h j k l ⌫               / - | < > ; & $ * ⌫
       ⇧  z x c v b n m  ↵               #+= ' " { } = ( ) ↵
       ?123 Ctrl , ␣ . áç ⌨↓             abc Ctrl , ␣ . áç ⌨↓

#+=    [ ] ! ? # % ^ ~ ` \        áç     á à â ã é ê í ó ô õ
       _ + @ : Esc Tab Home ↑ End ⌫      ú ü ç ñ ª º ° ± £ ⌫
       ?123 PgUp PgDn , Del . ← ↓ → ↵    ⇧  « » ¿ ¡ § ´ ¨  ↵
       abc Ctrl , ␣ . áç ⌨↓              abc Ctrl , ␣ . ?123 ⌨↓
```

* **⇧** once is one capital; a second tap is Caps Lock (a bar under the
  arrow); a third turns it off. It works on the accents too (Á, Ç, Ñ…).
* **Ctrl** is one-shot: the next letter goes as a control character.
* The symbols page is ordered by what the Inferno shell and Limbo use most;
  navigation keys share the second symbols page, with the arrows laid out
  as a cross under Home/↑/End.

The idea of separate letter, symbol and navigation pages comes from the
SolarOS screen keyboard (`src/services/solar_os_screen_keyboard_layout.c`
in nilseuropa/solar_os); the pt-BR page and the shell-first ordering are
ours.

E-ink rules: a key acts on **release** (and only if the finger is still on
it), nothing is drawn for a press, the sound tick (when the sound is on)
is the acknowledgement, and only the latched keys (Shift, Caps, Ctrl) are
drawn reversed. Keys are 40×28 logical px (8.6 × 6.0 mm) on the 400×240
screen and twice that at scale 1. Two tones only, so the panel uses its
mono update.

## Virgil, the control panel

Virgil is Dante's guide through the Inferno; `wm/virgil` guides you through
the device's settings. Start menu → *virgil*, or a tap on the tray. It is
made for a finger, and nothing is squeezed onto one screen:

* the **home page** is a grid of big tiles (two columns, four rows at 2x,
  about 192×45 logical px), each with the setting's name and what
  it is set to now;
* a tile opens the setting's **own page**: one tall row per choice (400×43
  at 2x), with a radio mark on the one in use;
* a page that holds more than fits has the **scroll bar** of the Shell and
  the Log, at its left: its arrows move one row, its trough a page, and the
  slider can be dragged. The **wheel** of a mouse (over `cpu`; the Sticky has
  no mouse of its own) moves a row. A **finger** drags the page itself, 12 px
  or more, mostly vertical;
* the rows move whole, and are drawn when the movement rests: once when the
  finger lifts, and at most twice a second under the scroll bar, whose slider
  follows at once (`settler()`). The touch panel reports each move of a held
  finger as another press, so Virgil keeps the first press until the release;
* **progress and errors** are a box in the middle of the window
  (`pageui->box`, `appl/sticky/lib/pageui.b`). It does not move or blink.
  The check for updates and the catalog have a **Stop** button; what cannot
  be given up half way (joining a network, writing the flash) has none. An
  error has **OK**. The title bar works while the box is up, and the box goes
  to the task bar with its window;
* **Back** is at the left of the page line, on every page but the first, which
  has no line; **_** (to the task bar) and
  **×** (close) are in the title bar, on every page. The marks and arrows are drawn, not
  font glyphs, so they stay crisp at both scales;
* at scale 1 (800×480) everything, fonts included, is twice the size, so a
  tile is about as big under the finger as at scale 2.

| Tile | Page | Applies |
|---|---|---|
| Wi-Fi | status (network, signal, address), networks in range, known networks, disconnect | at once (`/data/wifinets`) |
| Theme | Paradiso, Purgatorio, Inferno, each with what it is for | after **Restart now** (`theme=`) |
| Scale | Large (2×), Small (1×) | after **Restart now** (`scale=`) |
| Power | Saver, Balanced, Performance, with clock and trade-off | at once, kept (`/dev/power`, `power=`) |
| Charger | On, Off (for a Sticky that lives on USB) | at once, kept (`charge=`) |
| Sound | On, Off (the tick of the buttons and keys) | at once, kept (`sound=`) |
| Time zone | region, then place, each with its UTC offset and time now | at once (`timezone=`) |
| Wallpaper | None, or a picture: the ones that come with the system, then yours | at once (`wallpaper=`) |
| Board | the sensors, live (once a second while open): battery, current in mA, climate (°C, % humidity), motion (g) and rotation (°/s) from the IMU, sound level from the microphone, the clock chip; then processor, uptime, memory, system version, network, screen, zone | (shows only) |
| Updates | this system's version; **Check for updates** reads the newest GitHub release, **Install** writes it into the other A/B slot, **Restart now** boots it on trial, then **Keep this version** or **Go back** ([ota.md](ota.md#from-virgil)) | over the air, `/data` kept |
| Apps | installed apps (**Open**, **Remove**) and **Get apps**, the catalog ([apps/README.md](../apps/README.md)) | `/data/apps` |
| Services | the background services installed from the catalog: **Start** / **Stop**, **Start at boot**, and the settings each one declares ([apps/README.md](../apps/README.md#services)) | `service=` entries of `/data/config` |
| Restart now | appears, in reverse video, while a theme or scale waits | restarts the device |

A pending theme or scale also adds a **Restart now** row to its own page.
A second Virgil only brings the open one to the front (`/chan/virgil`). The
panel redraws after a tap, and once a minute only if something it shows
changed; the Board page, once a second while it is open (never under a
finger: a redraw in the middle of a swipe would lose the release). The
sound level is "dB below full scale" of the microphone, not a calibrated
dB SPL: the board has no reference for the microphone's sensitivity. A new setting is one more tile.

The one-setting shell commands `power`, `charge`, `scale` and `sound` stay
(`docs/power-profiles.md`).

## The house style: build like Virgil

Virgil is the model for every app of the window system. A new app, or an old one being redone, follows
these rules:

* **A title bar with the app's name only**, as in every other window. Under
  it, where there is a way back or something to do to the whole page, one
  page line: Back, the page's name, the page's buttons.
* **A box that tells what is going on.** While the app works it says so at
  once, in words, in a box over the page (`pageui->box`): *Scanning...*,
  *Joining casa...*, *Restarting...*. An error goes there too, with OK. One
  box, still, no spinners: on e-ink it is one small update, and the person
  always knows why they are waiting. Give it a Stop when the work can stop.
* **Big targets, one per thing.** A row or tile is at least 40 logical px
  tall (43 at 2x) and as wide as it can be; the whole row is the target,
  not a little button inside it. The touch panel's release drifts, so act
  on the release of a press that started on the same target.
* **Scroll, do not cram.** When there is more than fits, a scroll bar at the
  left like the Shell's, by whole rows, and the finger drags the rows. Never
  smooth scrolling: the rows are drawn once, when the movement rests.
* **Each row says what it is and what it is now.** A bold name, a small
  line under it with the current value or what the choice is for; a radio
  mark on the choice in use, a chevron on a row that opens a page.
* **Ink on paper.** Black on white, 1px rules, no shadows, no grey fills,
  so it is the same in the 1-bit Paradiso theme. Reverse video (white on
  black) only for the one thing that needs doing now, such as *Restart
  now* or *Join*.
* **Drawn marks, not glyphs.** Arrows, chevrons, radio marks and the
  close cross are small images drawn for the scale, so they are crisp and
  big at 1x and 2x alike. At scale 1 everything, fonts included, doubles.
* **Quiet when nothing changes.** Redraw after a tap; on a timer only if
  something shown changed (Virgil's `statekey`). Every redraw is a panel
  refresh and costs battery.
* **Fonts**: `lucidasans/boldlatin1.8` for names and the header,
  `lucidasans/latin1.7` for the small lines (13 and 10 at scale 1).

`appl/sticky/settings/virgil.b` is the reference code: `render()`,
`touch()`, the page list with `first`, and the glyph images.

## Wallpaper

The desktop can show a picture instead of the theme's plain colour:
Virgil → *Wallpaper*, then a picture. The wm shows it at once (where no
window covers the desktop; what a window uncovers later shows it too).

* **Where pictures come from**: `/lib/wallpapers` (two that come with the
  system, *Nine circles* and *Paradiso rays*, drawn for it by
  `scripts/mkwallpapers.py`), then `wallpapers/` on the microSD card
  (`/n/sd/wallpapers`) and `/data/wallpapers`.
* **Formats**: PNG, JPEG, GIF, or an Inferno image (`.bit`), up to 1
  megapixel: decoding is plain Limbo in the Dis heap, so a phone's photo
  has to be made smaller first. `scripts/mkwallpaper.py photo.jpg` crops
  it to 5:3, scales it to 800×480 and turns it grey.
* **How it is drawn**: grey, scaled to cover the screen (the middle is
  kept), and put in the panel's 4 tones with an ordered 4×4 dither:
  stateless, so a piece redrawn later matches its neighbours, and no
  error-diffusion worms on the e-ink.
* **How the wm keeps it**: the screen's fill is an image as big as the
  screen, so a new picture is drawn into it in place; decoding runs in a
  process of its own so the wm never waits; the desktop that is showing is
  repainted through a mask with a hole for every window
  (`setwallpaper`, `paintwall` in `wm.b`; `module/wallpaper.m`).

## Wi-Fi

`appl/sticky/lib/wifinet.b` (`module/wifinet.m`) keeps the radio's side in
files, and Virgil and `wmstart` share it:

* **Status**: the network, its signal (Excellent, Good, Fair, Weak, and the
  dBm) and the IP address, from `/net/ether0/ifstats` and `/net/ipifc`.
* **Networks in range**: opening the page scans (a few seconds), strongest
  first, one row per name, with the security and "saved". A tap on a saved
  or open network joins it; any other opens the **password** page: an entry
  at the top with the on-screen keyboard docked under it, **Show**, and
  **Join** (Enter does it too). A network is only remembered once it
  joins, so a wrong password is not tried again.
* **Known networks**: every network joined, most recent first, in
  `/data/wifinets` (attrdb, one `essid=… psk=… [auth=wpa3]` entry per
  network, mode 0600; [settings.md](settings.md)). Each one: **Connect** or
  **Forget**.
* **Joining** writes `join 'essid' 'passphrase' [wpa3]` to
  `/net/ether0/clone` (the kernel keeps it in memory only), and then
  restarts the address: the old `ip/dhcp` (its
  pid in `/tmp/dhcp.pid`) goes, the interface is bound afresh and a new
  `ip/dhcp -r -m` runs.
* **Automatic**: the kernel joins nothing by itself; at boot `wmstart`
  scans and joins the strongest known network in range, and tries again every two minutes while the link is
  down. **Disconnect** stops that until the next join (`/tmp/wifi.off`).

Settings are attrdb pairs in `/data/config`, the same format as `ndb`, in
a file of their own: `ndb` is the network database (hosts, DNS, services)
and fits names, not a theme ([settings.md](settings.md)).

## Time zone

Daytime reads `/locale/timezone` in Inferno's classic format (standard and
daylight names and offsets, then the daylight saving intervals). The
upstream zone files stop being right in 2019 (Brazil dropped its summer
time that year, among others), so `scripts/mkzones.py` builds them from the
IANA tz database for 2024–2037, for a list of 55 places, and writes the list
Virgil shows (`/locale/zones`: region, file, label).

The pick is kept as `timezone=/locale/America_Sao_Paulo` in
`/data/config`; sysinit writes that path to `/tmp/timezone` and binds it over
`/locale/timezone` at boot, and Virgil rewrites `/tmp/timezone` on a new
pick, so it reaches every window at once. The toolbar's clock
notices the change at its next tick (10 s) and reloads Daytime.

## Network

With a network card present, the boot does what used to be typed by hand:

```
; ndb/dns; ndb/cs
; echo bind ether /net/ether0 > /net/ipifc/clone
; ip/dhcp -r -m /net/ipifc/0          # background: retries, renews the lease
```

dns reads the servers from `/net/ndb` when it needs them, so it can start
before DHCP answers. On a WiFi build `wmstart` joins the strongest known
network in range (`/data/wifinets`) right after. In QEMU (`QEMUETH=1`, `qemu-session.py
--net`), a shell opened from the menu resolves `github.com` with nothing
typed first.

## Themes

A theme is the Tk palette, the title bar colours and the desktop colour
(`module/theme.m`, `appl/sticky/lib/theme.b`). The name is kept as
`theme=` in `/data/config`; without it the default is **Paradiso**.

| Theme | Look | Why |
|---|---|---|
| **Paradiso** (default) | 1 bit: black on white paper, white desktop, windows boxed by a black line, the same dotted title bar on every window | every Tk colour is black or white, so the panel only ever needs its fast mono update and nothing ghosts in grey |
| **Purgatorio** | paper widgets, grey desktop and grey idle titles | the 4-tone design of `docs/ux-design.md`: grey only where nothing changes often |
| **Inferno** | the stock Inferno look: grey widgets, blue focus, grey desktop | the classic |

How it works:

* **Kernel** (`libtk/colrs.c`, `libtk/utils.c`): `tkthemectl()` overrides
  the built-in Tk colours for every toplevel made afterwards. In **mono**
  mode every colour Tk allocates is thresholded to black or white (what is
  near paper, luminance ≥ 0xC0, is white; the rest ink, the same cut the
  panel driver makes for its top level), and the 3D reliefs are flat 2D:
  an ink line all round, no half shadow (a raised window border on white
  paper used to show only its bottom and right side). So even an app that
  hard-codes `#dddddd` or a grey selection comes out in two tones. The one
  exception is `#c0c0c0`, the **dot grey**: a tiled 2×2 pattern with one
  black dot, still pure black and white for the panel, used for the idle
  title bars.
* **`/dev/theme`** (`os/reterminal-sticky/devsensors.c`): one setting per
  line, `reset`, `mono 0|1`, or `fg|bg|select|selbg|selfg|activebg|
  activefg|disabled|highlight #rrggbb`; reading it shows the current ones.
* **Limbo**: `wmstart` writes the theme there at boot; `wm` paints the
  desktop with the theme's colour; the title bars (`appl/sticky/lib/
  titlebar.b`) take the focused and idle colours from it.

The title bars: every window has the same one (`appl/sticky/lib/titlebar.b`,
through `tkclient` or `wmclient`), a dotted grey bar with the name on a strip
of paper. The window that has the keyboard shows only its name reversed,
white on black. A window has the focus only when it takes the keyboard, as
in stock Inferno (a shell does; Memory and the clock never do). The stock
Inferno theme keeps its blue focused bar. The title is bold and a little
larger than the text font; the buttons are flat, 24×20, only a glyph in the
bar's own colours (close ×, maximise □ where the window can grow, to the task
bar _), drawn as 1-bit images by `scripts/mktitlebits.py`. At scale 1 on the
panel all of it is twice the size. A 1-pixel rule closes the bar.

The bar says the app's name and nothing else. An app with pages (Virgil,
the tasks) has a **page line** under it, 24 px: Back, the page's name and the
page's own buttons. What is going on is said in a box over the page.

Open windows keep the colours they were made with, so a new theme waits
for a restart, like the scale. Images keep their greys (the About
picture). `wmclient` programs draw their own content, but their border
follows the theme; acme is black, paper and dots in a 1-bit theme.

## Tarefas, the to-do list

Start menu → *tarefas*. A to-do list for anything that fits in a line:
chores, errands, a shopping list. It is built the Virgil way (big rows,
a tap acts on release, one two-tone redraw per tap, the sound tick as
the acknowledgement):

* the **list page** has one 34 px row per item with a box on the left; a
  tap ticks the item (done) or unticks it. What is still to do comes
  first, in the order it was added, and ticked items go to the end, so
  the first page is always what is left. The page line says *5 of 6
  left*; a list longer than four rows has the scroll bar, and the finger
  drags it;
* **+** opens *Novo item*: an entry with the on-screen keyboard docked
  under it. Enter (or *Adicionar*) adds the item and keeps the page open
  for the next one; *Voltar* hides the keyboard;
* **Editar** has *Remover os feitos*, *Desmarcar todos* (to use the same
  list again) and every item with an × that removes it.

The list is `/data/todo`, plain text written again after every change,
one item per line, `- ` (to do) or `x ` (done) before the name, so a
restart or a flat battery loses nothing. `echo '- pagar a luz' >>
/data/todo` from a shell adds an item too; the list rereads the file
when it is brought to the front.

## Files

| File | What |
|---|---|
| `inferno-os/appl/sticky/wm/wmstart.b` | the window system's start: theme, network, wm + toolbar |
| `inferno-os/appl/sticky/lib/services.b`, `cmd/service.b` | the services: what is installed, its settings, start and stop, `service boot` at start-up |
| `inferno-os/appl/sticky/cmd/sysinit.b` | the init: `/data/config` to the ctl files, `#i`, then wmstart or sh |
| `inferno-os/appl/sticky/wm/wm.b` | `dock` for the keyboard; desktop colour from the theme; no `exit` |
| `inferno-os/appl/sticky/wm/toolbar.b` | menu without Exit, the Log on a task button, keyboard button, tray |
| `inferno-os/appl/sticky/wm/keyboard.b` | `wm/keyboard` |
| `inferno-os/appl/sticky/settings/virgil.b` | `wm/virgil` |
| `inferno-os/appl/sticky/wm/todo.b` | `wm/todo`, the to-do list |
| `inferno-os/appl/sticky/lib/theme.b`, `module/theme.m` | the themes |
| `inferno-os/appl/sticky/lib/titlebar.b` | title bar colours from the theme |
| `inferno-os/libtk/colrs.c`, `libtk/utils.c` | Tk theme and 1-bit mode |
| `inferno-os/os/reterminal-sticky/devsensors.c` | `/dev/theme` |
| `inferno-os/appl/sticky/lib/wifinet.b`, `module/wifinet.m` | WiFi: scan, join, known networks, the address |
| `scripts/mkzones.py`, `rootimg/locale/` | the time zones |
| `scripts/qemu-session.py` | QEMU driver: UART lines, taps and screendumps on one timeline |
