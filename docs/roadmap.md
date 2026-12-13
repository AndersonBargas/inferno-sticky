# Roadmap — Inferno on the reTerminal Sticky (ESP32-S3)

## Phase 0 — Hardware and `wm`

- [x] **0.0 Boot on silicon**: canonical layout, entry in **IRAM**
  (0x40378004) with the ROM cache init (`callx8`), a single pool in the D window,
  console on UART0 and USB-Serial/JTAG, `ckimage.py` in the build.  On the
  Sticky: `Inferno`, `164 KB livres`, `disinit` loads the sh (§45–§48).
  - Confirmed on silicon: `echo ok` and `echo segunda` (§49).
- [x] **0.0b Root FS in DRAM**: console FS (19.6 KB) in `.dramro`; the S3's
  IROM and IRAM are instruction-only (a byte-wise data read gives
  LoadStoreError).  The full FS (200 KB) waits for PSRAM.
- [x] **0.1a PSRAM in the kernel** (rounds 53-54, §50-§51)
  - Octal init in the kernel itself (`psram.c`), no special bootloader:
    pins/IO_MUX, CS1, mode registers via ROM (windowed ABI, `callx8`), cache
    phases and MMU.  8 MB mapped at 0x3C800000-0x3D000000 (entries 128-255).
  - **Slow phase (20 MHz) before the register commands** — it is what IDF
    does in `mspi_timing_enter_low_speed_early()`; silicon failed at 80 MHz
    reading the MRs (all returned 0x2b).  §51.
  - PSRAM at 40 MHz in the cache (no tuning, which IDF only requires above
    40; falls back to the probe clock if the test fails); flash untouched
    (80 MHz).
  - Pool: 268 KB DRAM + 8064 KB PSRAM (2083 pages); framebuffer at
    0x3C800000.  Fallback: without PSRAM the kernel boots with 164 KB.
  - Bonus: the cache MMU is shared between I and D; DROM moved from
    0x3C010020 (entry 1, collided with the 2nd IROM page) to 0x3C400020
    (entry 64) and the app_desc became readable.
  - Missing: confirm on the Sticky (`psram: ok`, "8332 KB livres", `[YI]`).
    The init now prints the register/efuse/IO_MUX dump before each step
    (§51.3) — the console log decides the next step.
- [x] **0.1b full root FS in DROM** (§52): `.dromro` + parameterised
  `mkroot.py` + runtime table selection (fallback to the console FS).
  108 qids / 210,979 B, sum 0x17979579 (§58.6).
- [x] **0.2 Fix the wm's `spawn command`** (§53.1): the GC was scanning the
  wrong pool (`heapmem == mainmem`); with three pools the `spawn` child runs.
- [x] **0.3 "About Inferno" print** (§55/§56): framebuffer -> PNG
  (`out/fb-wm.png`), and the same image on the e-ink panel.
- [x] **0.4 Toolbar + shell window** (`wm/toolbar`, full `/dis/sh.dis`).
  (`out/fb-toolbar.png`, QEMU: 32 px bar with the start icon and the "Log"
  button; the whole wm About).  Bonus: `/dis/sh.dis` became the **full**
  shell (41,262 B) -- the small one does not implement the `Sh` interface the
  toolbar uses (`stringlist2list`, `Context.*`), and the loader turned the
  missing import into a nil frame (`mframe`) instead of a link error.
  Added `/dis/lib/arg.dis` (recompiled: the tree's copy has real signatures
  and the host limbo uses 0), `/icons/tk/vitasmall.bit` and
  `/fonts/misc/latin1.6x13[.font]`; `wmstart` now launches the toolbar; the
  bar's `layout()` is fixed at 32 px (the icon is 32x32; before the bar was
  18 px and clipped); layer `delete` now redraws the root About
  (`drawabout`) and the 7x7 touch marker is gone.  Still missing:
  flash/photograph on the Sticky and useful menu commands
  (`/lib/wmsetup`, `wm/sh`): today it has only 1 item ("shell") which does
  not run yet.  §59.
- [x] **0.5 Pointer / touch events**: GT911 on the GPIO2/3 I2C by bit-bang
  (`os/esp32s3/touch.c`), probe with INT reset (0x5D/0x14, product ID "911"),
  20 ms polling and injection through `mousetrack` into `#m`; the wm logs
  down/up (the 7x7 marker was instrumentation and left in §59).  Mapping
  portrait -> landscape -> 400x240 screen (`swap180`).  Validated in QEMU
  (init fails cleanly + `TOUCHTEST` proves the path up to the e-ink refresh);
  **on silicon the probe passes** (`911` at 0x5D, 480x800 config, npts=5,
  13 Tx/8 Rx channels, gains 1/2, checksum ok, chip wakes, clear and wake ok)
  and **with a real finger touch WORKS**: 9 taps with varying coordinates,
  `wm: touch down/up`, 7x7 marker drawn and e-ink refresh with a different
  hash; the corners confirmed the swap180 map (raw (431,767) -> screen (16,24)
  at the top left; raw (437,19) -> (390,21) at the top right).  The path
  GT911 -> touch.c -> `mousetrack` -> `devpointer` -> `wm` -> marker ->
  refresh is proven end to end (§57.9.1).  Bonus: `conf.nproc` 8 -> 16 with
  PSRAM (touch overflowed the table), the rule that a kproc must never
  `return`, the note that `delay(1)` is ~3-10 ms (not 1 ms) in this port,
  and `touch.o` depending on `.imgconf` in the Makefile (otherwise the image
  mixes builds with/without TOUCHDIAG).  Clicking the titlebar X closes the
  Tk client window (confirmed by the user on silicon).
- [x] **0.6 Tk clients at boot** (§58): `wm/about` starts as a client, the wm
  accepts `!reshape` and maps it, and the widgets appear on e-ink (tkclient
  titlebar + label).  The cause of `cachechars` was `L""` (2-byte wchar_t on
  this target) read as a 4-byte `Rune`: the loop ran past the NUL and walked
  out of the string.  Bonus: drawing a client window (layer) now marks the
  panel (`devdraw.c:addflush` with `softscreen==0`), `/dis/wm/wmstart.dis`
  starts wm+about without argv, and `pelm/fffd.9` closed the last
  "getsubfont: can't open".  Validated in QEMU and **on silicon**
  (`out/panel-tk.jpg`: wm About window + Tk client window with titlebar and
  label on the panel).  Only the log recapture is missing (this round's log
  came out corrupted).  The 3 little black squares that are not in the
  framebuffer are ghosting from the previous session's markers (the
  coordinates match, §58.8.1); the 7x7 marker left in §59 and the clear pass
  on the first refresh of the boot is still pending (optional).
- [x] **0.7 I2C and sensors** (§60): the touch bit-bang engine (`touch.c`)
  became `os/esp32s3/i2c.c` with two buses and a QLock per bus, and the
  drivers of the Sticky's real sensors came in -- RTC **PCF8563** (0x51,
  GPIO0/1), T/H **SHT40** (0x44), IMU **LSM6DS3TR-C** (0x6a/0x6b) -- plus
  the passive buzzer on GPIO48 and the `#S` device, which exposes
  `/dev/{rtc,th,imu,buzzer,scan}` as text.  Added `rootimg/dis/cat.dis`
  (749 B) because the FS had no program that read a file.  This is the merge,
  into the main tree and on top of the §59 toolbar, of a patch from a
  parallel session (isolated copy); the patch applied cleanly and no toolbar
  file changed.  Full FS 114 qids / 251,371 B in DROM (251,644 B of
  262,144 B, ~10.3 KB free); app 696,608 B, entry 0x40378004, `ckimage.py`
  ok.  Validated in QEMU on both images (shell: `cat /dev/scan`, `cat
  /dev/th`, `echo 440 200 > /dev/buzzer`; wm+toolbar: 5 e-ink refreshes,
  no exception).  Missing: silicon (flash and photograph), PDM, the BQ27220
  gauge and the LEDC.

## Phase 1 — InferNode + awesome-inferno (research and import)

- [ ] 1.1 Read InferNode (build structure, modern Limbo, 9P, drivers).
- [ ] 1.2 Scan awesome-inferno (drivers, draw, networking, devices).
- [ ] 1.3 Import what is cheap and useful (build, limbo, module fixes).

## Phase 2 — Real memory and screen

- [x] 2.1 PSRAM in the kernel (see 0.1): Dis pool + framebuffer (§50/§51).
- [x] 2.2 800x480 2bpp framebuffer + the Sticky e-ink driver (§56):
      SSD1677, 4 tones, init + grey refresh on silicon; About Inferno on glass.
- [x] 2.3 Dis pool in PSRAM (`conf.base1` wiring).

## Phase 3 — Networking

- [ ] 3.1 9P over UART/USB-serial (the cheapest "real" network).
- [ ] 3.2 WiFi: evaluate (a) Espressif blob in a separate image exposed over
      9P, (b) companion ESP32 coprocessor, (c) native driver (not viable in
      the short term).
- [ ] 3.3 Bluetooth: same decision as 3.2.

## Phase 4 — Modernisation (other kernels)

- [ ] 4.1 Study what is worth taking from FreeBSD (VFS/namespace, network
      drivers, TCP/IP).
- [ ] 4.2 Decide what to port: isolated TCP/IP stack, drivers, tools.
- [ ] 4.3 Integrate without breaking Inferno's namespace model.

## Principles

1. Always validate on the esp32s3 QEMU before hardware.
2. One blocker at a time; document it in `docs/port-plan.md`.
3. Prefer 9P/a coprocessor to porting closed blobs.
4. **Never** trust QEMU for the S3 memory map: it models neither the aliased
   D/IRAM nor the caches (see §45.2).  Check against `soc.h` and
   `esp_system/ld/esp32s3/memory.ld.in`.
