# VT → wm handoff, and two dead-tap bugs

Round 87 session.  The console (`/dis/vt.dis`, docs/port-plan.md §90) hands the
glass to `mesa` or `wm` from the prompt.  The Mesa handoff had been validated;
the `wm` handoff had not, and the owner's report was: typing `wm` prints that it
is starting, and **nothing happens**.  Separately, tapping the X on the About
window appeared to do nothing.

Both are fixed.  The Qtests and the evidence are below; the delivered image is
`out/flash-vt2.bin`.

## 1. The wm hung at `startinput("kbd")`

QEMU, `wm` typed on the VT's UART console, with the wm instrumented per call:

```
vt: console em 2210ms (pipes+sh=120ms; sh -i, 0 fontes)
wm: ctxt ok
wm: window ok
wm: reshape ok
wm: onscreen ok image=1
wm: startinput kbd          <-- and nothing ever again
```

`wmclient`/`wmlib` start the keyboard by opening `/dev/keyboard`; the kernel
blocks that open because the VT still owned the device:

* `devpointer.c:pointeropen` admits **one** open at a time (`mouse.ref` check);
  `pointerread` holds `mouse.q` across the blocking read.
* `devcons.c:consread` for `#c/keyboard` takes `kbd` qlock and holds it while
  `qread` sleeps.  A second opener blocks in `consopen`'s `qlock(&kbd)`.

The VT opens both devices at boot (`setupio`) and its readers were parked in
those reads forever, so `wm`'s `startinput("kbd")` (or `"ptr"`) never returned.
The VT also kept consuming whatever arrived, so even a reader that did not block
would have stolen the app's input.

### Fix (in `vt.b`)

1. The input devices get a **private fd group**: `startshell()` spawns the shell
   and its pipe readers, then `spawn tick()`, then `pctl(Sys->FORKFD, nil)`;
   `setupio()` opens `/dev/pointer` (ORDWR) and `/dev/keyboard` in that group.
   The shell's own group (and the `sh`'s `FORKFD`) never contains the devices.
2. `releaseinput()` wakes each reader out of its read and waits for it to leave:
   a 1 px pointer move (moves do not enter `ptrq`, so the app only sees the
   restored position) and one rune on `/dev/kbdin`, the console's injection
   port.  The wake event is dropped by the reader (`ptrdead`/`kbddead`), so it
   is not delivered to the app.
3. `pctl(Sys->NEWFD, nil)` drops that whole group.  This is what runs
   `pointerclose`/`consclose` (Limbo has no `close(2)`; leaving the fds
   unreferenced would wait for the GC).  The app then re-opens the devices
   itself.
4. The console is re-opened and dup'ed onto 0/1/2 for the app, so its
   `sys->print` still lands on the UART.
5. `wm` now hands over to `/dis/wm/wmstart.dis` (wm + toolbar + About), not the
   bare `/dis/wm/wm.dis` — the bare wm has no argv, so it only paints the
   background and waits for clients, which also looked like "nothing happened".

Full bring-up after the fix (UART log):

```
wmstart: wm + /dis/wm/toolbar.dis
wm: ctxt ok
wm: window ok
wm: janela e entrada ok
wm: antes makescreen / allocate ok / draw ok / makescreen ok
wm: antes wmsrv init / wmsrv init ok
wm: antes file2chan / file2chan ok
wm: spawn command argv=/dis/wm/toolbar.dis
command: chamando /dis/wm/toolbar.dis
toolbar: menu last index=0
wm: join cliente id=0/1/2
wm: req id=2 n=31 !reshape . -1 0 0 284 210 place   (About)
```

## 2. The About window's X

Two independent races made the X look dead; both were reproduced in QEMU and
fixed.

### 2a. A window is mapped before it receives input

`tkclient`/`wmclient` clients call `onscreen()` (which maps the window) before
`startinput("ptr")`.  The wm forwarded pointer events only to clients whose
`Ptrstarted` flag was set, and *dropped* the others.  A tap in that window
(right after the window appears) was lost.

Fix (`wm.b`): a bounded per-client `Ptrpend` queue.  Events for a client that is
already on the glass but has not yet sent `start ptr` are kept and replayed, in
order, when `start ptr` arrives (`ptrpendflush`); the queue is dropped when the
client leaves.  Log when it happens:

```
wm: touch down x=271 y=13
wm: req id=2 n=9 start ptr
wm: 1 evento(s) de ponteiro guardados para o cliente 2
wm: touch up x=271 y=13
```

### 2b. The console window covered the About for a moment

`toolbar`'s `consoleproc` maps its full-screen console window (400x204 at 0,0)
and then iconifies it (`. unmap` → `delete .`).  The About was spawned
concurrently, so for a moment the z-order had the console over the About: a tap
on the About's X was hit-tested against the console window (which was about to
disappear), while the e-ink panel was still showing the About.  Result: the X
"did nothing".

Fix (`toolbar.b`): `consoleproc` drains the pending Tk window requests after
`task` (so the `delete .` really reached the wm) and answers a second `sync`;
`init` waits for that second sync before spawning `/dis/wm/about-orig.dis`.  The
About is therefore created after the console window is gone, and its first tap
cannot be stolen.

### 2c. An identical reshape raised the window

Opening the Log window afterwards put it *behind* the About: the focus change
(`haskbdfocus`) made the About's `tkclient` call `update`, which re-sent an
identical `!reshape`, and `wm.b:reshape()` called `c.top()` unconditionally.

Fix: track `same := w != nil && w.r.eq(r)` and only raise when the rectangle
actually changed.  The Log now opens on top:

```
wm: req id=1 n=24 !reshape . 3 0 0 400 206
wm: req id=1 n=5 raise
```

## 3. Evidence

The delivered image was built from the committed tree (a clean copy of `HEAD` +
these three Limbo files, to keep an unrelated in-progress WiFi edit out of the
image):

```
out/flash-vt2.bin  sha256 dddd68daeb4b377a69561e110a8589e03fbf304c6631116a0baa6eeee9a2bfe5  (16 MB)
kernel.bin         sha256 1a3889f4b8001a26ba92a887fd8d369556ecf99aff2c103c2379ecc34bf56300
entry              0x4037800c   (ckimage: compatible with the IDF bootloader)
flags              INITMOD=/dis/vt.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1
                   CPUMHZ=160 IDLEGC=1 HOTDEC=1 BATGUARD=1 BATLOW=15
```

Boot to prompt, the on-screen keyboard and `ls /dis` typed by touch (three
taps on `l`, `s`, space, `/`, `d`, `i`, `s`, Enter):

| shot | sha256 |
|---|---|
| `out/vt2-prompt.png` | `8901b115…` |
| `out/vt2-kbd.png` | keyboard open |
| `out/vt2-ls.png` | `984fe61b…` (deterministic across rebuilds) |
| `out/vt2-wm.png` | `63c77a93…` (About + toolbar) |
| `out/vt2-wm-closed.png` | `66537cec…` (after the X) |
| `out/vt2-wm-log.png` | `35757e45…` (Log window on top) |
| `out/vt2-mesa.png` | `f59873ec…` (VT → Mesa handoff) |

The standalone Mesa reference frame is unchanged:
`INITMOD=/dis/mesa.dis` + `CLICK=234,47` still gives
`5b1a4a2c5ba209ba9df084acd14ef2614c025b05d9b3323c47a5301c93ceaf38`
(`out/mesa-frame2.png`).

A VT trace build (`Trace: con 1` in `vt.b`, delivered value is 0) logs each
consumed tap; `out/vt-trace.log` shows the event reaching the editor and the
partial refresh right after:

```
vt: tap 200,120 -> teclado
epd: r#3 … [0 17 400 240] nchg=6449 … why=mono
vt: tap 280,160 -> tecla 'l'
epd: r#4 … [0 56 400 69] nchg=56 … why=mono
vt: tap 56,160 -> tecla 's'
epd: r#5 … nchg=51 … why=mono
…
vt: tap 296,224 -> tecla 10
epd: r#11 … nchg=48 …
epd: r#12 … nchg=1720 … why=clean      (ls output)
```

## 4. QEMU device model vs the VT

The touch path in QEMU is: monitor `mouse_move`/`mouse_button` → the GT911
device → a GT911 report → `touch.c` → `mousetrack` → `/dev/pointer`.  The
device model emits panel coordinates (800x480); `touch.c` applies the
`TMSWAP180` map and divides by 2 for the 400x240 screen, then the launcher
injects 400x240 coordinates by doubling them.  The bugs above were **not** in
that mapping: the kernel log showed the correct screen coordinates
(`touch: raw=(453,257) … tela=271,13 b=1`) and the wm read the events
(`wm: touch down x=271 y=13`).  The loss was in the VT's device ownership and
the wm's z-order/startup, which are the same code on silicon.  The "device
model" side simply cannot type on the UART, which is why `scripts/vt-session.py`
exists (UART chardev + monitor socket + timed taps/screendumps).

## 5. Roteiro

Build (from the repo root; `hostbuild/limbo` needed, see docs/limbo-host.md):

```sh
cd inferno-os
../hostbuild/limbo -I module -o ../rootimg/dis/vt.dis appl/vt/vt.b
../hostbuild/limbo -I module -o ../rootimg/dis/wm/wm.dis appl/sticky/wm/wm.b
../hostbuild/limbo -I module -o ../rootimg/dis/wm/toolbar.dis appl/sticky/wm/toolbar.b
cd os/esp32s3
make rootfs
make image INITMOD=/dis/vt.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 \
    CPUMHZ=160 IDLEGC=1 HOTDEC=1 BATGUARD=1 BATLOW=15
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-vt2.bin \
    inferno-os/os/esp32s3/rootfs.img
```

On the glass: `wm` on the prompt opens wm + toolbar + About; tap the About's X
to close it; the `Log` button opens the kernel log window and its X iconifies it
again.  `mesa` still hands over to Mesa.

QEMU (400x240 coordinates; the panel is 2x):

```sh
# prompt / keyboard / ls typed by touch
CLICKS="200,120;280,160;56,160;136,224;280,192;88,160;248,128;56,160;296,224" \
  CLICKAT=13 TAPGAP=1.4 CLICKHOLD=0.2 POSTCLICK=12 \
  HEADLESS=1 SHOT=out/vt2-ls.png ./scripts/run-qemu-display.sh out/flash-vt2.bin

# wm by touch (w=56,128 m=248,192 Enter=296,224), then the About X at 47 s
python3 scripts/vt-session.py --img out/flash-vt2.bin \
  --clicks "13:200,120;15:56,128;17:248,192;19:296,224;47:271,13" \
  --shotat 60 --shot out/vt2-wm-closed.png --log out/vt2-wm.log

# UART typing instead of touch (same image): wm at 18 s, shot at 55 s
python3 scripts/vt-session.py --img out/flash-vt2.bin \
  --at 18 --send 'wm' --shotat 55 --shot out/vt2-wm.png
```

## 6. Still open

* **Panel vs framebuffer latency**: the wm hit-tests the framebuffer, but a
  black-and-white e-ink panel can be ~1 s behind.  The two startup races above
  removed the known cases where a tap hit a window that was not on the glass;
  a general "hit what the panel shows" would need the last flushed frame, not
  the current one.
* A real finger swipe (the VT's scrollback) and ^C on the shell keep the
  caveats from port-plan §90.10.
* The wm's window borders are 1 px; the touch targets are the titlebar buttons
  (32x24 logical), not the thin borders.
