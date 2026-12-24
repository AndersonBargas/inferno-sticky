# A fast `wm` on the e-ink panel

The `wm` was slow on the Sticky because almost every gesture ended in the
**grey full refresh** (1.2 s of waveform, ~1.4 s on the glass, the whole
panel flashing).  The mono partial (~0.3 s of waveform, no flash) only
accepted a change whose pixels all went to black or white, and the `wm`
is full of grey:

* the desktop background (`16r777777FF`, dark grey);
* the title bar of a window without focus (`#aaaaaa`, light grey);
* Tk's bevels (the dark shade of `#dddddd`), selection, disabled text.

So opening the menu, opening or closing a window, changing focus or moving
a window all sent some pixel to grey, and the driver chose the grey full.
A text widget with the focus (`wm/sh`) also blinked its caret: one partial
refresh every 500 ms, which the next tap had to wait behind.

## What changed

1. **Dithered grey in the fast partial** (`epd.c`, `EPDDITHER=1`, the
   default with `EPDPARTIAL=1`).  A change that sends pixels to grey is now a
   mono partial too: dark grey goes out as a checkerboard of panel pixels,
   light grey as one black pixel in each 2x2 cell, the way e-readers run
   their fast mode.  At 235 ppi the pattern reads as grey.  A shadow
   (`dithfb`) records which pixels on the glass are dithered, so the next
   partial knows which panel pixels are black and which white under them
   and drives only the ones that change.  A grey full (boot, the periodic
   clean when the screen goes quiet, a change over `EPDAREAPCT`) paints
   true greys again and clears the shadow.  As a side effect a true grey
   going to black is now driven (the plain mono coding left it grey).
   The driver keeps the last frame and the one being sent as 2-bit levels,
   this shadow as one bit a pixel and the wear as one byte: 156000 bytes at
   scale 2 and 624000 at scale 1, besides the GREY8 framebuffer.  Without
   memory for one of them the screen is still right, with more fulls.
2. **Area limit 75 %** (`EPDAREAPCT`, was a fixed 40 %): opening a large
   window (About, the shell) changes 50-65 % of the pixels and used to be a
   full; the `wm` starting (88 %) still is.
3. **No caret blink on e-ink** (`libtk/utils.c` `tknoblink`, set by the
   Sticky's `screen.c`): the caret stays shown.  Upstream behaviour is
   unchanged on every other port.
4. **No print per request or per touch-up in `wm.b`**: the console is a
   synchronous UART, and one gesture makes several requests.

## Measured (QEMU, same scripted session)

`wm` started from the vt, then: menu, About, menu, memory, two taps,
About's X, menu, shell, menu, a tap outside it.

| | grey fulls | partials | per gesture |
|---|---|---|---|
| before | 13 of 13 gestures, plus one partial every 0.5 s from the caret | 6 (caret) | ~1.3 s, panel flashing |
| after | 0 (only the `wm` start) | 13 | ~0.46 s, no flash |

QEMU models the waveform times (1.2 s grey, 0.3 s partial) and what the
partial drives on the glass, not the panel's optics: on the Sticky the
grey full is ~1.4 s and the partial ~0.5-0.9 s.  Whether the dither looks
right, and how much ghosting large partials leave before the periodic
clean, has to be judged on the glass.

## When a refresh goes out, and when it fails

- **Quiet, up to a limit.** The driver waits for the client to stop
  drawing (`EPDQUIET`, 100-400 ms) so that one action is one image. A
  client that never stops (typing, a page that ticks) gets an image
  `EPDMAXWAIT` ms after its first drawing not yet shown (500; `maxwait N`
  in `/dev/epdctl`, 0 = no limit), but never sooner than one quiet window
  after the previous refresh. In the 2026-12 field log 19 of 32 refreshes
  had waited more than 1.5 s, up to 5 s. Sixty commands typed into the
  shell in 12 s (QEMU): one image at the end before, one every ~1.2 s now.
  The `epd: r#` line ends in `cap=1` when the limit started the refresh;
  `draw` + `wait` in it is the age of the first drawing.
- **The shadow is committed at the end.**  What the driver believes is on
  the glass changes only when the waveform and the power-off are confirmed.
  A transfer that fails, a BUSY that does not rise or does not fall, on
  SPI2 or bit-bang, leaves the panel *unknown*: the next refresh is a whole
  grey full (`why=recover`), tried at once, then at the next quiet moment.
  Two refreshes in a row that fail turn the panel off until a reboot.
- **A clean is owed until a grey full ran.**  The battery guard holds it
  back (checked again once a minute); a failed one does not count.
- **The clean goes where it shows least.**  It is a flash: the glass goes
  white and the same image comes back.  Once due (`EPDPARTMAX` partials or
  worn pixels) it replaces the next change of 10% of the screen or more
  (`EPDCLEANPCT`), or waits for 5 s without drawing (`EPDCLEANMS`;
  `cleanidle N` in `/dev/epdctl`), or goes after 20 more partials
  (`EPDPARTCAP`).  At 1.5 s and 10 partials it flashed in the pauses of
  someone typing (field log, 2026-12-22: 4 times in 3 minutes, 3 of them
  with not one pixel to change).
- **The first refresh of a boot wipes the glass.**  E-ink keeps the image
  from before the reset, and one grey full to white left it showing
  through.  The first full now starts with the inverse pass the sleep
  screen uses (all black, then the image), ~0.8 s more; skipped on a low
  battery.  Whether one pass is enough has to be judged on the glass.

`scripts/test-epd.sh` runs the driver on the host against a model of the
panel and causes each of these failures.

## Switching it at run time

```
cat /dev/epdctl              # scale 2 / dither on / reinforce 4 / maxwait 500 / cleanidle 5000
echo dither off > /dev/epdctl   # true greys, grey full on every grey change
echo dither on > /dev/epdctl
echo maxwait 800 > /dev/epdctl  # wait longer for a client that keeps drawing
echo cleanidle 15000 > /dev/epdctl  # flash only after 15 s without drawing
```

Turning it off asks for a grey clean at the next quiet moment, so the
dithered greys on the glass become true greys.  It is not saved across a
reboot yet; that belongs in the settings app.
