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
   and drives only the ones that change.  The fulls (boot, the periodic
   clean, a change over `EPDAREAPCT`) keep the dither: see "Black and
   white fulls" below.  As a side effect a true grey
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
  full (`why=recover`), tried at once, then at the next quiet moment.
  Two refreshes in a row that fail turn the panel off until a reboot.
- **A clean is owed until a full ran.**  The battery guard holds it
  back (checked again once a minute); a failed one does not count.
- **The clean goes where it shows least.**  It is a flash: the glass goes
  white and the same image comes back.  Once due (`EPDPARTMAX` partials of
  200 pixels or more, `EPDPARTALL` of any size, or worn pixels) it replaces the next change of 10% of the screen or more
  (`EPDCLEANPCT`), or waits for 5 s without drawing (`EPDCLEANMS`;
  `cleanidle N` in `/dev/epdctl`), or goes after 14 more partials
  (`EPDPARTCAP`).  At 1.5 s and 10 partials it flashed in the pauses of
  someone typing (field log, 2026-12-22: 4 times in 3 minutes, 3 of them
  with not one pixel to change).
- **The first refresh of a boot wipes the glass.**  E-ink keeps the image
  from before the reset, and one grey full to white left it showing
  through.  The first full is now the black and white one.  Whether one is
  enough has to be judged on the glass.

## Black and white fulls

On the Sticky the screen turned grey and dirty within some ten partials of
a clean, however the cleans were counted.  Four other firmwares for this
panel ([MicroPython](https://github.com/carlosperate/micropython-reterminal-sticky),
[Sticky OS](https://github.com/Sticky-OS/sticky-os),
[Sticky Bunny](https://github.com/limengdu/reTerminal_Sticky_Bunny),
[Tesserae](https://github.com/dmellok/tesserae-device-firmware)) differ
from what this driver did in two ways, both changed on 2026-12-24:

- **They clean with the panel's black and white full** (`0x22=0xF7`,
  `0x21=0`, the image in both planes).  We used the 4-grey waveform (`0xD7`), which expects a
  white glass and does not clear what is on it.  Every full is now `0xF7`,
  greys as the dither.  True greys are left for the sleep screen, after a
  `0xF7` that clears the glass, and for `dither off`.  No partial runs over
  a grey image: the next refresh is a full (`why=greys`).
- **None has a reinforcing partial.**  Ours drove every pixel towards the
  colour it already had, every 4 partials, which charges the glass (the
  MicroPython driver warns about it).  It is gone: after 24 of them in a
  row the blacks were light grey and a clean did not bring them back.

The cost is a longer flash: 1.7 s on the Sticky, against 1.2 s of the
4-grey one.

`echo wipe 3 > /dev/epdctl` drives the whole glass black and then white
three times and shows the screen again, for a glass that holds a charge.

## The partial's own waveform

On the glass (photos, 2026-12-24) a better clean was not enough.  Right
after it the blacks are solid; after 20 partials of a small block, the
block is still solid and the black nobody redrew is blotchy.  So it is the
partial that spoils the pixels it leaves alone.

The panel's own fast partial (`0x22=0xFC`) decides what those pixels get.
SolarOS runs well on the same device with a waveform of its own: five
pulses of 8 frames, only for the pixels that change, and 0 V for the
others.  The partial does the same now (`loadlut()` in `epd.c`; the
waveform is Apache 2.0, see `NOTICE.fastwave` next to it).  It is loaded
after a reset or a full, partials in a row go without a reset, and the
power goes off after each one.  About 0.45 s, as before.

On the glass (photos, 2026-12-24): after 20 partials there are no
blotches, but with SolarOS's VCOM, -1.2 V, the still black is weaker all
over, and a plain `clean` brings it back.  With -1.5 V the owner found the
screen good after the same 20; the background is a little less light, so
do not go further.  One test for each value, judged by eye.

Every partial scans the whole glass, so the small ones,
the clock's too, now count towards a clean: `cleanevery N`, 20.  More
than that was not tried.  To compare, on a glass that a clean
leaves solid, photograph after each line (`fadetest N` is one clean and
then N partials of a small block; 0 is the clean alone):

```
echo partial otp > /dev/epdctl; echo fadetest 20 > /dev/epdctl
echo partial pulse > /dev/epdctl; echo fadetest 20 > /dev/epdctl
```

`scripts/test-epd.sh` runs the driver on the host against a model of the
panel and causes each of these failures.

## Switching it at run time

```
cat /dev/epdctl              # scale 2 / dither on / maxwait 500 / cleanidle 5000 / cleanevery 20 / full mono / partial pulse
echo dither off > /dev/epdctl   # true greys, grey full on every grey change
echo dither on > /dev/epdctl
echo maxwait 800 > /dev/epdctl  # wait longer for a client that keeps drawing
echo cleanidle 15000 > /dev/epdctl  # flash only after 15 s without drawing
echo shown 5000 > /dev/epdctl  # wait, 5 s at most, until all that was drawn is on the glass
```

Turning dither off asks for a clean at the next quiet moment, so the
dithered greys on the glass become true greys.  It is not saved across a
reboot yet; that belongs in the settings app.
