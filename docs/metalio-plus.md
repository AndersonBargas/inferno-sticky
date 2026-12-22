# Metalio E-Ink4 Plus

> **Resumo em português.** `os/metalio-plus/` é a placa: ESP32-S31, e-paper
> de 4,7", toque, teclas e luz frontal. O `wm` abre no emulador da Espressif
> e responde a toques e teclas simulados, e o driver faz a varredura do
> painel nele, mas o emulador **não tem painel**: nada disto rodou no
> aparelho. O 4G, a câmera e a bateria ainda não têm driver.

The board is an ESP32-S31 (see [`riscv.md`](riscv.md)) with an E0470A14
e-paper panel, 1216x684, without a controller: the chip makes the waveform.

```sh
export RISCV=/path/to/riscv32-esp-elf/bin/riscv32-esp-elf-
./scripts/smoke-plus.sh               # needs esp-emu and esptool 5.7; with
                                      # ESPEMU_TOOLS it tests the touch too

cd inferno-os/os/metalio-plus         # or by hand
make rootfs && make -j8 image && make flash
esp-emu --chip esp32s31 --firmware flash.bin --skip-rom --skip-bootloader \
	--cosim-board emulator.json
```

`^P` on the console sends the screen, for `scripts/fbdump2png.py`.
`emulator.json` stands in for the board's chips.  `scripts/plus-board.py` does
too, and can touch the screen (`--tap SECONDS:X:Y`, in panel pixels) and press
keys (`--key SECONDS:NAME`).

## Files

| File | What it does |
|---|---|
| `board.h` | pins and addresses, for hardware 1.4 (two pins differ on 1.2) |
| `board.c` | TCA9555 expander, and the TPS65185 that makes the panel's supplies |
| `epd.c` | the scan, and the process that updates the panel |
| `epdimg.c` | screen to panel: turn, scale, dither, bus lines; tested on the host by `scripts/test-epdimg.sh` |
| `touch.c` | FT6336U touch controller, to `/dev/pointer` |
| `keys.c` | the keys, and `#B`: `/dev/buttons` and `/dev/light` |
| `light.c` | the front light |
| `screen.c` | the memory `devdraw` draws on |

The pins, times and supply sequence were read in the maker's firmware
(<https://github.com/CloudZao/metalio-e-ink4-plus>); the code is not theirs.

## How the panel is driven

- The LCD peripheral sends the lines from PSRAM, the RMT makes the gate
  clock, and the interrupt at the end of a scan starts the next.  A scan is
  11.8 ms.  An update is 18 scans that drive and 2 that do not.
- Only pixels that change are driven.  After 40 updates, once idle, every
  pixel is driven to its opposite and back.  The first update after a boot
  also wipes the panel, whose contents nobody knows.
- Black and white only; greys are dithered.  Real greys need a waveform
  calibrated on the glass.
- The waveform is a fixed count of scans, for some 25 °C.  In the cold the
  image will be faint; the temperature is not read yet.
- The supplies go off after 3 s without an update.
- The screen is 342x608, two panel pixels to one, upright
  (`BOARD_PORTRAIT`, `BOARD_SCALE`).

## Touch

The FT6336U holds its INT pin low during a touch; the point is read every
10 ms meanwhile.  One finger only.  Its reset line is also that of the 4G
modem and the camera, so it is pulsed once, at the boot.

The maker's firmware updates the chip's own at boot; this one never writes it.

## Keys

Home, back and next, under the panel, belong to the touch chip, which reports
them at y = 1600.  Volume up, volume down and power are on the expander.  A
read of `/dev/buttons` waits for an event: `volup down`, `volup long` (held
700 ms), `volup up`.

While nobody reads it, back and next type `Pgup` and `Pgdown`, and holding
home turns the light on or off.  Volume and power do nothing else yet: the
power key does **not** turn the device off.  The BOOT key is not read.

## Front light

```sh
echo 40 > /dev/light       # brightness, 0 to 100
echo 40 80 > /dev/light    # and warmth: 0 is cool, 100 warm
```

100 is a duty of 10% on each LED, the most the maker's firmware uses; the
driver allows no more.  The light starts off, and the setting is not kept
over a restart.

## Tested, and not

On the emulator: the supplies come up and go down in order and never without
the outputs disabled; each scan has 693 gate pulses of 15.9 us, none cut
short; the picture sent equals the screen, pixel by pixel; without an
expander, a TPS65185 answer, PWR_GOOD, a rail or PSRAM the panel stays off
and the system runs.  Two simulated taps open the start menu and a shell,
the keys give their events, and the light gets the duty asked for.  Without the touch chip the system runs.

Only the device can show:

- whether the image appears, the right way up and dark enough;
- the clock of the bus: the divider bits that ESP-IDF does not have come
  from the maker's code;
- VCOM: -1.2 V is their default, and panels differ;
- whether a touch lands where the finger is, and on the keys;
- how bright the light is;
- which hardware revision it is.  On 1.2, `XSTL` and `MODE` are other pins.

Before the first boot on a device, save its flash
(`esptool read-flash 0 0x1000000 original.bin`), to be able to go back.
