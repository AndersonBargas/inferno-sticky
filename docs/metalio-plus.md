# Metalio E-Ink4 Plus

> **Resumo em português.** `os/metalio-plus/` é a placa: ESP32-S31, e-paper
> de 4,7", toque, teclas, luz frontal, bateria e modem 4G. O `wm` abre no emulador da Espressif
> e responde a toques e teclas simulados, e o driver faz a varredura do
> painel nele, mas o emulador **não tem painel**: nada disto rodou no
> aparelho. Segurar power por 3 s desliga; sem uso, ele apaga a luz em 5 min
> e, sem cabo, desliga em 30 min. O 4G começa desligado e
> liga com `echo on > /dev/modem`; só foi testado com um modem simulado. A
> câmera ainda não tem driver.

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
keys (`--key SECONDS:NAME`); with `--modem`, `scripts/nt26.py` is the 4G
modem.

## Files

| File | What it does |
|---|---|
| `board.h` | pins and addresses, for hardware 1.4 (two pins differ on 1.2) |
| `board.c` | TCA9555 expander, and the TPS65185 that makes the panel's supplies |
| `epd.c` | the scan, and the process that updates the panel |
| `epdimg.c` | screen to panel: turn, scale, dither, bus lines; tested on the host by `scripts/test-epdimg.sh` |
| `touch.c` | FT6336U touch controller, to `/dev/pointer` |
| `keys.c` | the keys, and `#B`: `/dev/buttons`, `/dev/light`, `/dev/battery`, `/dev/poweroff`, `/dev/idle`, `/dev/modem` |
| `modem.c` | the 4G modem, as `/net/ether0` |
| `light.c` | the front light |
| `battery.c` | the battery's gauge and the charger |
| `power.c` | turning the board off |
| `idle.c` | what to do when nobody uses it |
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
home turns the light on or off.  Holding power for 3 s always turns the
board off.  Volume does nothing else yet.  The BOOT key is not read.

## Front light

```sh
echo 40 > /dev/light       # brightness, 0 to 100
echo 40 80 > /dev/light    # and warmth: 0 is cool, 100 warm
```

100 is a duty of 10% on each LED, the most the maker's firmware uses; the
driver allows no more.  The light starts off, and the setting is not kept
over a restart.

## Battery

```sh
cat /dev/battery           # voltage=3900mV percent=78% current=-150mA status=discharging
echo now > /dev/poweroff
```

The board comes with one of two gauges, a BQ27220 or a CX2271, and the driver
finds which.  The percentage comes from the voltage, by the maker's discharge
curve; while charging it is a straight line, so it jumps when the cable goes in
or out.

Of the charger (CX25601N) only the current is set: 960 mA, for the cell and
for the input, and no watchdog.  The maker uses 1000 mA, which the chip rounds
the same way, and also raises the charge voltage to 4.4 V; here it stays as
the chip has it, so a full charge may hold a little less.

## Turning off

The light goes out, the panel goes white, and once the key is up the pin that
the supply's controller watches gets the maker's 15 pulses, up to three times.
If the board is still on after that, the screen and the light come back.  The
same happens by itself at 3.1 V without a cable.  A press that began before
the boot does not count.

## Unused

```sh
cat /dev/idle              # 300 1800 awake 80MHz
echo 60 600 > /dev/idle    # doze after 1 min, off after 10; 0 is never
```

After 5 minutes without a touch, a key or a program that takes half of the
CPU, the light goes out and the CPU goes from 80 to 40 MHz, on the crystal.
The screen stays and programs go on; the next touch or key acts as always, and
brings the light back.  After 30 minutes, without a cable, the board turns
off, and **what was open is lost**.  If the charger does not answer, a cable is
assumed.  The setting is not kept over a restart.

This is not the chip's light sleep, which stops its clocks.  The maker's
firmware had to correct ESP-IDF's to get the PSRAM back after it, and the
emulator does not have the wake-up the keys use, so it waits for a device to
measure.  So does running faster than the 80 MHz the bootloader leaves: the
chip goes to 320, maybe with another core voltage.

## 4G

```sh
echo on > /dev/modem           # off after every boot
cat /dev/modem                 # state, operator, signal, SIM, firmware, IMEI
echo sim internal > /dev/modem # or external
echo at AT+CPIN? > /dev/modem  # any command; the reply is in the next read
echo off > /dev/modem
```

**It uses the SIM's data from the moment it is on**, and nothing turns it off
but `off` or a restart.  An address comes by itself some 20 s after `state
connected`, as `ip/dhcp` tries again only so often.  A failure shows as
`reason`, and is tried again every minute.  The SIM's choice is the modem's to
keep; a PIN is not asked for, so the SIM must not have one.  Calls and SMS are
not done.

The modem is an NT26, on UART2 at 2 or 3 Mbaud, whichever it answers at.  The
UART carries frames, with an Ethernet packet or the text of an AT command, and
two pins say which side is awake (`modem.c` has the protocol).  To us it is a
router at 192.168.10.1.  The first time, if the maker's firmware has not done
it, the driver sets that network mode, which the modem keeps.

There is an NT26 for each region, and the maker's code does not say which one
the board has: `firmware` in `/dev/modem` tells.  Without the bands of the
operator it stays in `searching` and then fails with `no network`.

The emulator has only UART0 and 1, so its tests use an image built with
`MODEMUART=1`; **that image does not find the modem on the device**.

## Tested, and not

On the emulator: the supplies come up and go down in order and never without
the outputs disabled; each scan has 693 gate pulses of 15.9 us, none cut
short; the picture sent equals the screen, pixel by pixel; without an
expander, a TPS65185 answer, PWR_GOOD, a rail or PSRAM the panel stays off
and the system runs.  Two simulated taps open the start menu and a shell,
the keys give their events, and the light gets the duty asked for.
Both gauges are read, and the board is told to turn off, by the key and by an
empty battery, with the supplies and the light already off.  Without the touch
chip the system runs.  With the simulated modem, which does what the maker's
firmware expects of it, the radio connects, the address comes by DHCP and
packets of 1400 bytes come back whole.

Only the device can show:

- whether the image appears, the right way up and dark enough;
- the clock of the bus: the divider bits that ESP-IDF does not have come
  from the maker's code;
- VCOM: -1.2 V is their default, and panels differ;
- whether a touch lands where the finger is, and on the keys;
- how bright the light is;
- how much current each state takes;
- whether the pulses turn it off, with and without a cable;
- whether the modem does what the simulated one does, on UART2, and whether
  the interrupts keep up with it: `lost` in `/net/ether0/ifstats` counts;
- the sign of the current, and how far the percentage is from the truth;
- which hardware revision it is.  On 1.2, `XSTL` and `MODE` are other pins.

Before the first boot on a device, save its flash
(`esptool read-flash 0 0x1000000 original.bin`), to be able to go back.
