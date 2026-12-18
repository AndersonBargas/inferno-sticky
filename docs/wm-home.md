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

`/dis/wm/wmstart.dis` is the default `INITMOD` (`os/esp32s3/main.c`). It

1. applies the screen scale kept in `/data/scale` (`/dev/epdctl` takes it
   only before the screen is attached);
2. applies the theme kept in `/data/theme` (see [Themes](#themes)): the Tk
   colours go to `/dev/theme` before the first toplevel exists;
3. runs `wm` with `wm/toolbar` as its first client.

## The toolbar

```
+----+--------------------------------------+-----+----------------------+
| ⌂  | task buttons                          | ⌨  | ☁ ▭ ♪ ◔ ▮▮▮▮ 78%  14:32 |
+----+--------------------------------------+-----+----------------------+
start                                        keyboard  tray
```

* **Start menu**: shell, acme, charon, memory, virgil, log, about. The Log
  window (what programs print on `/chan/wmstdout`) no longer takes a task
  button; it opens from the menu and hides again with its close button.
* **Keyboard button** (⌨): shows or hides the on-screen keyboard.
* **Tray**: the clock and the battery always; the other icons only when
  the thing they stand for is there or on, so the bar stays quiet:

  | Icon | Shown when | Read from |
  |---|---|---|
  | Wi-Fi fan, 1–4 bars | there is a network card (empty fan: link down) | `/net/ether0/ifstats` |
  | speaker | the sound tick is on | `/dev/buttonsinfo` |
  | microSD | a card is up | `/dev/sd0ctl` |
  | cloud (outline: connecting) | `cftunnel` runs | `/tmp/cftunnel` |
  | battery gauge + %, or a plug | there is a fuel gauge (plug: charging) | `/dev/battery` |
  | `14:32` | always (`--:--` before the clock is set) | `/dev/time`, local time when `/locale/timezone` exists |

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
* a tap on it never takes the keyboard focus: the key goes, through the
  wm's `key` request, to the window you were typing into;
* the ⌨↓ key, the toolbar button, or `echo toggle > /chan/keyboard` hides
  it (the program ends).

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
the device's settings. Start menu → *virgil*, or a tap on the tray. One row
per setting, the current choice in reverse video:

| Row | Choices | Applies |
|---|---|---|
| Theme | Paradiso, Purgatorio, Inferno | after **Restart now** (`/data/theme`) |
| Power | Saver, Balanced, Performance | at once, kept (`/dev/power`, `/data/power`) |
| Scale | 1x small, 2x large | after **Restart now** (`/data/scale`) |
| Sound | Off, On (the tick of the buttons and keys) | at once, kept (`/data/sound`) |
| Charge | Off, On (the charger, for a Sticky that lives on USB) | at once, kept (`/data/charge`) |

Under the rows: one line with the profile's (or the picked theme's)
description, the battery and the uptime, and the pending restart. A second
Virgil only brings the open one to the front (`/chan/virgil`). The panel
redraws after a tap, and once a minute only if something it shows changed.

The one-setting shell commands `power`, `charge`, `scale` and `sound` stay
(`docs/power-profiles.md`).

## Themes

A theme is the Tk palette, the title bar colours and the desktop colour
(`module/theme.m`, `appl/sticky/lib/theme.b`). The name is kept in
`/data/theme`; without it the default is **Paradiso**.

| Theme | Look | Why |
|---|---|---|
| **Paradiso** (default) | 1 bit: black on white paper, white desktop, black focused title | every Tk colour is black or white, so the panel only ever needs its fast mono update and nothing ghosts in grey |
| **Purgatorio** | paper widgets, grey desktop and grey idle titles | the 4-tone design of `docs/ux-design.md`: grey only where nothing changes often |
| **Inferno** | the stock Inferno look: grey widgets, blue focus, grey desktop | the classic |

How it works:

* **Kernel** (`libtk/colrs.c`, `libtk/utils.c`): `tkthemectl()` overrides
  the built-in Tk colours for every toplevel made afterwards. In **mono**
  mode every colour Tk allocates is thresholded to black or white (what is
  near paper, luminance ≥ 0xC0, is white; the rest ink, the same cut the
  panel driver makes for its top level), and the 3D reliefs are drawn white
  above and black below instead of in shades of grey. So even an app that
  hard-codes `#dddddd` or a grey selection comes out in two tones.
* **`/dev/theme`** (`os/reterminal-sticky/devsensors.c`): one setting per
  line, `reset`, `mono 0|1`, or `fg|bg|select|selbg|selfg|activebg|
  activefg|disabled|highlight #rrggbb`; reading it shows the current ones.
* **Limbo**: `wmstart` writes the theme there at boot; `wm` paints the
  desktop with the theme's colour; the title bars (`appl/sticky/lib/
  titlebar.b`) take the focused and idle colours from it.

Open windows keep the colours they were made with, so a new theme waits
for a restart, like the scale. Images keep their greys (the About picture,
the title bar's button bitmaps); `wmclient` programs such as acme draw
their own colours.

## Files

| File | What |
|---|---|
| `inferno-os/appl/sticky/wm/wmstart.b` | the init: scale, theme, wm + toolbar |
| `inferno-os/appl/sticky/wm/wm.b` | `dock` for the keyboard; desktop colour from the theme; no `exit` |
| `inferno-os/appl/sticky/wm/toolbar.b` | menu without Exit, the Log without a task button, keyboard button, tray |
| `inferno-os/appl/sticky/wm/keyboard.b` | `wm/keyboard` |
| `inferno-os/appl/sticky/settings/virgil.b` | `wm/virgil` |
| `inferno-os/appl/sticky/lib/theme.b`, `module/theme.m` | the themes |
| `inferno-os/appl/sticky/lib/titlebar.b` | title bar colours from the theme |
| `inferno-os/libtk/colrs.c`, `libtk/utils.c` | Tk theme and 1-bit mode |
| `inferno-os/os/reterminal-sticky/devsensors.c` | `/dev/theme` |
| `scripts/qemu-session.py` | QEMU driver: UART lines, taps and screendumps on one timeline |
