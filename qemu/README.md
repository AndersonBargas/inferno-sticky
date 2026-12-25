# QEMU with the Sticky SSD1677 panel and GT911 touch

This directory holds **only the patches** and the build script. The binary and
the work tree live in `qemu/build/` and `qemu/build-src/`, both git-ignored.

## Provenance

| item | value |
|---|---|
| source | `https://github.com/espressif/qemu` |
| tag | `esp-develop-9.2.2-20260417` |
| commit | `40edccac415693c5130f91c01d84176ae6008566` |
| patch 1 | `patches/0001-esp32s3-ssd1677-panel.patch` |
| patch 1 sha256 | `94d161870c4075207db1d4498dfaf69a9a5d308bb33e4362663978385869daeb` |
| patch 2 | `patches/0002-esp32s3-gt911-touch.patch` |
| patch 2 sha256 | `f80717572e6ded87f4e223831a764314f47ab5615a6aab61f11ec72fda06f64d` |
| patch 3 | `patches/0003-ssi-psram-negative-address.patch` |
| patch 3 sha256 | `7145fdf3be80472e7a635bc896aa27612342084325cc5046c28cd11a605ebdfc` |
| patch 4 | `patches/0004-esp32s3-cache-flush-translated-code.patch` |
| patch 4 sha256 | `e58f006be0ceeeeaef92b36e5a0a7d6e780e85fbdfaca03f2bd1624304f17220` |
| patch 5 | `patches/0005-esp32s3-timg-watchdog-reset.patch` |
| patch 6 | `patches/0006-esp32s3-ssd1677-bit-bang.patch` |
| patch 5 sha256 | `f78f104d4def161265dad2bfdeb1fa4adeb993e755da7d602ef9f1f2341ce4a2` |

It is the same QEMU pin already installed in
`.espressif/tools/qemu-xtensa/esp_develop_9.2.2_20260417` — but that binary does
**not** have the `ssd1677`/`gt911` devices, hence the local build.

## What the patches do

1. `hw/display/ssd1677.c` (new) — 800x480 SSD1677 e-paper controller with two
   1-bpp planes and 4 tones, **plus** the GPSPI2 block (`0x60024000`) that feeds
   it, because the `esp32s3` machine does not model SPI2.
2. `hw/gpio/esp32_gpio.c` / `include/hw/gpio/esp32_gpio.h` — the original model
   only read `GPIO_STRAP`; now `GPIO_OUT`, `W1TS/W1TC`, `OUT1*` and
   `GPIO_IN/IN1` work, with `esp32_gpio_get_output_level()` (CS/DC/RST for the
   panel) and `esp32_gpio_set_input_level()` (BUSY back to the guest).
3. `hw/xtensa/esp32s3.c` — instantiates the panel at `DR_REG_SPI2_BASE` and
   disables `esp_rgb` (two graphical consoles: the frontend and `screendump`
   pick the wrong one). The `esp_rgb` block sits under a commented-out `#if 0`.
4. `hw/display/meson.build` — builds the new file.

Patch 2 adds the touch, at the GPIO level:

5. `hw/input/gt911.c` (new) — I2C slave following SCL=GPIO2/SDA=GPIO3
   (START/STOP, address, ACK, data), the GT911 register map (0x814E status,
   0x814F point, config 0x8047) and the QEMU input handler; the window pointer
   becomes a touch report.
6. `hw/gpio/esp32_gpio.c` / `include/hw/gpio/esp32_gpio.h` — models
   `GPIO_ENABLE(_W1TS/_W1TC)` and pull-ups, makes `GPIO_IN` the wired-AND of the
   open drain, and exposes `esp32_gpio_set_line_handler()` (guest transitions
   only).
7. `hw/xtensa/esp32s3.c` — instantiates `gt911` with the GPIO link and
   `pull_up=0x0c` (GPIO2/GPIO3).
8. `hw/input/meson.build` — builds the new file.

Patches 3 and 4 fix bugs in the stock models:

9. `hw/misc/ssi_psram.c` — `psram_read_data`/`psram_write_data` checked only
   the upper bound of the address, so a negative one (the kernel's PSRAM
   probe sends one) indexed before the buffer.  On macOS that read garbage
   quietly; a Linux x86-64 build segfaults right after `Loaded app`.
10. `hw/misc/esp32s3_cache.c` — mapping a flash page refills its copy with a
    host `memcpy`, which TCG does not see, so code translated from the page's
    old contents kept running.  With A/B slots (docs/ota.md) that is a new
    kernel written into a slot that already ran another one, then a reset:
    QEMU ran pieces of the old kernel and crashed.  The fix flushes the
    translated code when a flash page is mapped (silicon invalidates its
    cache at reset).

Patch 5:

11. `hw/xtensa/esp32s3.c` — the watchdogs of the timer groups were not wired to
    a reset; now they reset the chip, and the reset cause tells which one did
    (docs/health.md).  The RTC watchdog is still not modelled.

None of this touches the firmware: the kernel is still the same Sticky binary,
and the hardware build is unchanged.

## Build

Requirements (macOS/Homebrew): `glib`, `pixman`, `sdl2`, `libgcrypt`, `ninja`,
`meson`, `pkg-config`.

```sh
brew install glib pixman sdl2 libgcrypt ninja meson pkg-config
./qemu/build.sh                 # ~10 min on Apple Silicon with -j10
```

Output: `qemu/build/bin/qemu-system-xtensa` + `qemu/build/share/qemu/`
(the ROMs `esp32s3_rev0_rom.bin`/`esp32-v3-rom.bin` are required — hence
`ninja install`, not just copying the binary).

Check the device:

```sh
qemu/build/bin/qemu-system-xtensa -machine esp32s3 -display none -S \
    -monitor stdio <<< "info mtree" | grep ssd1677
# 0000000060024000-0000000060024fff (prio 0, i/o): ssd1677
```

## Run

```sh
./scripts/run-qemu-display.sh
# synthetic tap at (234,47) + screenshot (headless)
CLICK=234,47 HEADLESS=1 SHOT=/tmp/tela.png ./scripts/run-qemu-display.sh
```

Usage details, results and limits: `docs/qemu-display.md`.
