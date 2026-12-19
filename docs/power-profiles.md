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

The old names still work: `eco`/`econômico`, `equilibrado`/`bal`,
`desempenho`/`perf`.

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
| `/dev/power` | `profile=balanced cpu=160 beat=5000 wake=5000 quiet=150 wifips=on maxcpu=240 saved=ok uptime=123456ms autosleep=0 sleepmode=xtal sleepio=gpio sleeps=0 rejects=0 slept=0s lastwake=none` | `saver`, `balanced`, `performance`, `profile <name>`, `cpu 80\|160\|240`, `wifips on\|off\|auto`; `sleep [s]`, `autosleep <s>\|off`, `sleepmode xtal\|pll\|full`, `sleepio gpio\|rtc\|both\|none` ([light-sleep.md](light-sleep.md)) |
| `/data/power` | the profile applied at boot | the same commands, one per line (`#` comments); a `sleep` line is ignored |
| `/data/sleep` | `autosleep` and `sleepmode` applied at boot | the same lines |
| `/dev/epdctl` | `scale N` | `reboot` restarts the device |
| `/data/scale` | the scale the vt applies at boot | `1` or `2` |
| `/dev/battery` | fuel gauge, `percent=… status=…`; the kernel also reads it once a minute and logs `bat: 63% 3871mV -182mA 472/750mAh discharging` on the console at every percent step (at least every 10 min), with a `bat: ALERTA` at 15%, 5%, 2% and under 3400 mV while discharging. The same lines, prefixed with the uptime in minutes (`t=123`) and a `boot` line per start, go to `/data/batlog` (32 KB, then it starts over), so a run on battery can be read after the cell dies: `cat /data/batlog` | |
| `/dev/charge` | `on` or `off`: the charger (EN_BAT_CHGn, GPIO39) | `on`, `off` |
| `/data/charge` | `off` keeps the charger off from boot | one word |
| `/dev/buttonsinfo` | `… sound 0 …`: the buttons' release tick | |
| `/dev/buttonsctl` | | `sound on`, `sound off` |
| `/data/sound` | `on` turns the tick on at boot | one word |

`/dev/power` changes are immediate and volatile. The kernel applies
`/data/power` once at boot, right after `/data` is mounted. `saved=` in
`/dev/power` says how that went: `none` (no file), `ok`, `error`, or
`skipped(reset=0xNN)`. A boot after a watchdog, a brownout or a clock or power
glitch ignores the file and stays on `balanced`, so a profile that does not
hold on a given unit cannot put it in a reset loop.

`/data` is log-structured and a write does not truncate: a shorter text
written over a longer one keeps the old tail. The settings programs pad what
they write with blanks up to the old length, and the readers ignore blanks.
From the shell, remove the file first (`rm /data/power`) or write a line at
least as long as the one there.

From the shell:

```sh
cat /dev/power
echo performance > /dev/power             # now, until the next restart
rm /data/power; echo 'profile saver' > /data/power   # also at every boot
echo 'cpu 240' > /dev/power               # only the CPU
```

The screen scale itself (`/dev/epdctl`, `/data/scale`, the restart) comes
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
; scale 1                  # saves /data/scale and restarts at 800x480
; scale -n 2               # saves it for the next boot, no restart
; sound                    # off: the tick when a button is released
; sound on
; sound beep 440 200       # one beep, 440 Hz for 200 ms
```

`charge off` is for a Sticky that lives on USB: the battery stays at the
charge it has instead of sitting at 100 %, and the board runs from USB.
The boot turns the charger on (power.c, `powerhold`); the kernel then
applies `/data/charge` and `/data/sound` once, right after `/data` is
mounted (`boardload` in `os/reterminal-sticky/board.c`). Unplugged with
the charger off, the battery drains as usual and nothing turns the charger
back on until `charge on`.

There is no brightness command: the e-ink panel has no front light.

The sources are in `inferno-os/appl/sticky/cmd/`. They use the same
`sysset` module as the settings programs below.

## The settings programs

* **`wm/settings`**: the panel in the window manager, under *settings* in
  the toolbar menu. It has three buttons for the profile (the current one is in
  reverse video, with a one-line description), two for the scale (choosing
  one shows **Restart now**), and a status line with the battery and uptime.
  On a kernel without runtime scale (no `/dev/epdctl`) the scale shows as
  "Fixed at 2x" and its buttons do nothing. If the restart fails,
  `/data/scale` goes back to what it was, so the next boot is not a surprise.
  A tap applies and saves at once, like SolarOS's `power profile`. The window
  only redraws when something changed (after a tap, or when the battery
  reading moves), to spare the e-ink.
* **`settings`**: the same from the shell, for the vt:

  ```
  settings                      menu: type a number and Enter
  settings status
  settings power [saver|balanced|performance]
  settings scale [1|2]          saves and restarts
  ```

Both use `/dis/lib/sysset.dis` (`module/sysset.m`), the only code that
knows the file names. The sources are in `inferno-os/appl/sticky/settings/`.

The layout borrows from SolarOS's `setterm` panel and `power profile`
command: one list of settings with their current values, changes applied
immediately and saved. The implementation is Inferno's: files, not an API.
