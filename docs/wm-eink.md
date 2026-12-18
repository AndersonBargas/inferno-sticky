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

## Switching it at run time

```
cat /dev/epdctl              # scale 2 / dither on
echo dither off > /dev/epdctl   # true greys, grey full on every grey change
echo dither on > /dev/epdctl
```

Turning it off asks for a grey clean at the next quiet moment, so the
dithered greys on the glass become true greys.  It is not saved across a
reboot yet; that belongs in the settings app.
