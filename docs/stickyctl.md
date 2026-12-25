# Driving the Sticky over the cable

`scripts/stickyctl.py` taps, types and takes screenshots through the USB cable,
so a check on the device can run with nobody touching the glass:

```sh
P=/dev/cu.usbmodemXXXX
./scripts/stickyctl.py -p $P shot now.png
./scripts/stickyctl.py -p $P tap 15 224 wait 2 shot menu.png          # the start menu
./scripts/stickyctl.py -p $P tap 15 224 wait 2 tap 30 70 \
	until 'wm: join client' wait 2 type 'cat /dev/power'          # a shell, and a command in it
```

The steps run in order; the top of the script lists them. Coordinates are
pixels of the logical screen: 400x240 at scale 2, 800x480 at scale 1. Close any
serial monitor first: only one program can have the port.
The script lowers DTR and RTS together when it opens the port, because one before
the other resets the board (`openserial`).

## The kernel's side

`os/esp32s3/uart.c` takes two things out of what arrives on the console, before
the keyboard queue:

| Sent | What it does |
|---|---|
| Ctrl-P | sends the framebuffer, run-length coded, between `FBSTART` and `FBEND` (`scripts/fbdump2png.py`) |
| Ctrl-_ (0x1f), then `x y b` and a newline | a touch at `x y`: `b` is 1 pressed, 0 released |
| Ctrl-_, then `monitor` and a newline, after a second of silence | opens the emergency monitor ([monitor.md](monitor.md)); this one works with `/dev/eia0` open too |

The kernel says `uart: touch down x y` and `uart: touch up x y`, and
`uart: bad touch` for a line it refuses: another format, or a point outside the
screen. Nothing of the line reaches a program. No shell has to be open, which is
the point: keys go to the window with the focus, so before this somebody had to
open a shell by hand. While a program has `/dev/eia0` open (9P over the cable)
the line is not a console and the first two do not work.

It is in every image, releases included. Whoever has the cable can already
write the flash.

## What it does not test

- **The touch screen.** The touch enters where `touch.c` delivers what the GT911
  reported. The chip, its I2C bus, its sleep and wake, the mapping of the glass
  and whether a target is big enough for a finger need a finger.
- **The panel.** The screenshot is what the system drew. Ghosts, weak blacks,
  flashes and an image that never got to the glass need eyes or a camera.
- **The buttons.** There is no such command for Power, Up and Down.

## Test

`python3 scripts/stickyctl-qemu.py` (CI, about 30 s) opens a shell from the
start menu of the Sticky's image in QEMU, types into it, drags, sends lines
that must be refused, and opens the monitor.
