# Power profiles and the settings panel

The Sticky has three energy profiles and a settings program that switches
them, along with the screen scale. In keeping with Inferno, everything is a
file: the programs only read and write the files below, and the same can be
done from the shell with `cat` and `echo`.

## Profiles

| Profile | CPU | Touch idle wake | e-ink quiet window | Console beat |
|---|---|---|---|---|
| `saver` | 80 MHz | 10 s | 250 ms | 10 s |
| `balanced` (boot default) | 160 MHz | 5 s | 150 ms | 5 s |
| `performance` | 240 MHz | 1 s | 100 ms | 2 s |

WiFi power save follows the profile too: off in `performance` (the radio stays
awake, ping about 12 ms) and modem sleep in `balanced` and `saver` (the radio
sleeps between the AP's DTIM beacons; ping 100-200 ms, much less drain). It
changes at once when the profile changes, and `/dev/power` shows it as
`wifips=on|off`. See docs/network.md for the beacon-loss guard.

* **CPU**: the Limbo interpreter, the drawing path and the e-ink wait loops
  all scale with it. APB stays at 80 MHz at every frequency, so the UART, the
  panel's SPI, the buzzer's LEDC and the SYSTIMER (the kernel clock) keep their
  pace. Flash (80 MHz) and PSRAM (40 MHz) run from the MSPI clock, which does
  not follow the CPU.
* **Touch idle wake**: how often the GT911 kproc checks that the chip is
  alive while nobody touches it. Shorter means the first touch after a pause
  shows up sooner.
* **e-ink quiet window**: how long the panel waits for drawing to stop before
  it refreshes. Longer means fewer refreshes, so less energy and more delay.
* **Console beat**: the period of the `beat:` diagnostic line.

The profiles only change how the device works while it is awake. The idle
loop stops the core with `waiti` between interrupts (`IDLEWAIT=1`, the
default); stopping the whole chip is the light sleep, in
[`light-sleep.md`](light-sleep.md) (`sleep`, `autosleep` and `sleepmode` in
`/dev/power`).

### 240 MHz and the core voltage

IDF raises the digital and RTC LDO outputs ("dbias") before it lets the CPU
run at 240 MHz. The values are per chip, computed from factory calibration in
eFuse BLOCK1. `cpuset()` in `os/esp32s3/clock.c` does the same arithmetic as
IDF's `rtc_init.c` (`rtc_set_stored_dbias`), and writes the regulators through
the ROM's analog I2C routines. It saves the previous values on the way up and
restores them on the way down, so 80 and 160 MHz run exactly as before. Chips
without the calibration use IDF's defaults (28, about 1.2 V). The console
prints the values used:

```
cpu: 160 -> 240 MHz (period=2, LDO=0, dbias dig=28 rtc=28 efuse, saved 25/25)
```

### Clock-dependent code

`delay()` and `microdelay()` multiply by the current frequency (`CCOUNTDELAY`
counts CPU cycles; the old loops scale their iteration count), and the
frequency variable changes in the same critical section as the divider. So the
bit-banged I2C of the touch and the sensors, the panel's reset pulses and the
buzzer keep their real timing at 80, 160 and 240 MHz. Only a wait that is
already running when the clock changes is off, for that one call. The I2C
retries cover that.

## Files

| File | Read | Write |
|---|---|---|
| `/dev/power` | `profile=balanced cpu=160 beat=5000 wake=5000 quiet=150 wifips=on maxcpu=240 reset=0x1 resetok=1 uptime=123456ms autosleep=0 sleepmode=xtal sleepio=gpio sleeps=0 rejects=0 slept=0s lastwake=none` | `saver`, `balanced`, `performance`, `profile <name>`, `cpu 80\|160\|240`, `wifips on\|off\|auto`; `sleep [s]`, `autosleep <s>\|off`, `sleepmode xtal\|pll\|full`, `sleepio gpio\|rtc\|both\|none` ([light-sleep.md](light-sleep.md)) |
| `/data/config` | what the next boot applies: `power=`, `cpu=`, `autosleep=`, `sleepmode=`, `scale=`, `charge=`, `sound=` ([settings.md](settings.md)) | attrdb pairs; sysinit writes them to the files above |
| `/dev/epdctl` | `scale N` | `reboot` restarts the device |
| `/dev/battery` | fuel gauge, `percent=… status=…`; the kernel also reads it once a minute and logs `bat: 63% 3871mV -182mA 472/750mAh discharging` on the console at every percent step (at least every 10 min), with a `bat: ALERTA` at 15%, 5%, 2% and under 3400 mV while discharging. The same lines, prefixed with the uptime in minutes (`t=123`) and a `boot` line per start, go to `/data/batlog` (32 KB, then it starts over), so a run on battery can be read after the cell dies: `cat /data/batlog`. The same reading feeds the `battery` stream (`/mnt/streams/battery`, one event a minute for graphs, [streams.md](streams.md)) | |
| `/dev/charge` | `on` or `off`: the charger (EN_BAT_CHGn, GPIO39) | `on`, `off` |
| `/dev/buttonsinfo` | `… sound 0 …`: the buttons' release tick | |
| `/dev/buttonsctl` | | `sound on`, `sound off` |

`/dev/power` changes are immediate and volatile: the kernel reads no file.
At boot sysinit writes `power=` from `/data/config` to it
([settings.md](settings.md)), unless `/dev/power` says `resetok=0`: a boot
after a crash, a watchdog, a brownout or a clock or power glitch (`reset=` is the cause)
ignores the saved profile and stays on `balanced`, so a profile that does not
hold on a given unit cannot put it in a reset loop.

From the shell:

```sh
cat /dev/power
echo performance > /dev/power             # now, until the next restart
power saver                               # now, and saved for every boot
echo 'cpu 240' > /dev/power               # only the CPU
```

The screen scale itself (`/dev/epdctl`, `scale=`, the restart) comes
from the runtime scale work; the settings programs only use it.

## One command per setting

Like `wifi`, each setting has its own short command. With no arguments it
prints the state on one line; a change applies at once and is saved in
`/data`, so the next boot keeps it. `-t` changes it only until the next
restart. When the next boot would differ from now, the line says so
(`boot: …`).

```
; power                    # balanced	160 MHz
; power list               # the three profiles, * on the current one
; power saver              # now and at every boot
; power -t performance     # only until the next restart
; charge                   # on	78% charging
; charge off               # the battery stops charging (Sticky on USB)
; charge on
; scale                    # 2
; scale 1                  # saves scale=1 and restarts at 800x480
; scale -n 2               # saves it for the next boot, no restart
; sound                    # off: the tick when a button is released
; sound on
; sound beep 440 200       # one beep, 440 Hz for 200 ms
```

`charge off` is for a Sticky that lives on USB: the battery stays at the
charge it has instead of sitting at 100 %, and the board runs from USB.
The boot turns the charger on (power.c, `powerhold`); sysinit then
writes `charge=` and `sound=` from `/data/config`. Unplugged with
the charger off, the battery drains as usual and nothing turns the charger
back on until `charge on`.

There is no brightness command: the e-ink panel has no front light.

The sources are in `inferno-os/appl/sticky/cmd/`. They use the same
`sysset` module as the settings programs below.

## The settings programs

* **`wm/virgil`**: the control panel in the window manager, under *virgil*
  in the toolbar menu or a tap on the tray. One row per setting (theme,
  power profile, scale, sound, charger), the current choice in reverse
  video; the profile, sound and charger apply and are saved at once, the
  theme and the scale wait for **Restart now**. If the restart fails,
  `scale=` goes back to what it was, so the next boot is not a
  surprise. The window only redraws when something changed (after a tap,
  or when the battery reading moves), to spare the e-ink. See
  [`wm-home.md`](wm-home.md).
* The one-setting commands above, from any shell.

Both use `/dis/lib/sysset.dis` (`module/sysset.m`), the only code that
knows the file names. The sources are in `inferno-os/appl/sticky/settings/`
and `inferno-os/appl/sticky/cmd/`.

The layout borrows from SolarOS's `setterm` panel and `power profile`
command: one list of settings with their current values, changes applied
immediately and saved. The implementation is Inferno's: files, not an API.
