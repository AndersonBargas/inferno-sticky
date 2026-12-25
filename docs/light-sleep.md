# Light sleep

The ESP32-S3's light sleep stops the CPU and gates the digital clocks but
keeps the internal SRAM, the PSRAM and every register. When a wake source
fires, the kernel goes on from where it stopped: the processes, the
namespace, the window manager and the picture on the glass are all as they
were. It sits between the idle loop (`waiti`, the core stops between
interrupts but the 100 Hz tick, the PLL and every peripheral keep running)
and `poweroff` (the rail goes away and the next start is a boot).

The code is `inferno-os/os/esp32s3/sleep.c` (SoC) plus four hooks in
`inferno-os/os/reterminal-sticky/board.c` (the Sticky).

## What wakes it

| Source | Wakes | Why |
|---|---|---|
| Power, Up, Down buttons (GPIO4/5/6) | yes, on a low level | the deliberate way back |
| RTC timer | yes, when a time is given (`sleep 30`) | timed sleeps |
| Touch screen (GT911) | **no** | in a pocket the glass is touched all the time |
| UART / USB console | no | |

The touch controller is not just left out of the wake sources: before the
sleep the GT911 gets its own sleep command (`0x8040 = 5`, INT held low), so
it stops scanning, and on the way back whatever it saw is discarded (status
cleared, no touch pending). The press that wakes the device is swallowed
too: the window manager does not see its `down`, `long` or `up`. If the
GT911 does not answer after the wake, the touch kproc rearms it the same
way the idle recovery does.

## Using it

```sh
# or a short press of Power, as on a phone (another short press wakes it)
echo sleep > /dev/power            # sleep now, until a button
echo 'sleep 60' > /dev/power       # until a button, or 60 s at most
echo 'autosleep 300' > /dev/power  # sleep after 5 min without input
echo 'autosleep off' > /dev/power
echo 'sleepmode full' > /dev/power # see below; the default is xtal
echo 'sleepio gpio' > /dev/power   # which pad side arms the buttons, see below
echo 'powerkey off' > /dev/power   # Power no longer puts it to sleep (default: sleep)
cat /dev/power
```

The write returns when the device wakes up. `/dev/power` reports the state
at the end of its line:

```
... uptime=812345ms autosleep=300 powerkey=sleep sleepmode=xtal sleepio=gpio sleeps=4 rejects=0 slept=1830s lastwake=power
```

`lastwake` is `power`, `up`, `down`, `timer`, `rejected(0x…)` (a wake
source was already active when the sleep started) or `nosleep` (the chip
did not take the request; this is what QEMU shows).

When the chip rejects the request the console also prints one `sleep: diag`
line: the button levels seen by the digital GPIO and by the RTC IO side
(before the request / after the reject), the pending interrupt status of
both, any other pin that had a wake bit left set (`stray`, cleared for the
sleep and put back after it), and the raw, wake and reject cause registers.

### Which pad side wakes it: `sleepio`

The button wake is a low level on GPIO 4/5/6. The ESP32-S3 can watch it on
two sides of the pad, and `sleepio` picks which ones are armed:

| `sleepio` | Arms |
|---|---|
| `gpio` (default) | `GPIO_PINn` wake bit only (the TRM's light sleep path) |
| `rtc` | `RTC_GPIO_PINn` only |
| `both` | both, as IDF's `gpio_wakeup_enable` does |
| `none` | no button: timer only (`sleep N` needed), a test that leaves the GPIO source out |

The first silicon round armed `both` and every request was rejected with
cause 0x4 (GPIO) and no button pressed: the RTC IO side reads Up and Down
(GPIO 5/6) low while they are released (`rtcin=0x10`, `rtcst=0x60` in
sleep-r2), so `rtc` and `both` cannot work on this board as it is; `gpio`
is the default. If a
mode is rejected, the `diag` line says which side saw a low level.
`sleepio` can also be saved for the boot (`sleepio=` in `/data/config`).

The console prints one line on each side:

```
sleep: autosleep, mode xtal, wake on buttons
sleep: woke by power after 312.418 s (rtc 136250 Hz)
```

### The Power key

A short press of Power (released before the long press) puts the device to
sleep, and the next press wakes it; the waking press is swallowed, so it
does not put it back to sleep or reach the wm. This only happens while no
program reads `/dev/buttons`: a program that reads the buttons (the old
`vt` used Power for its keyboard) owns them. `powerkey off` turns it off;
`powerkey=off` in `/data/config` keeps it off from boot.

Held for 4 s, Power opens the power menu (`wm/power`, started by the
toolbar as `wm/power -d`): Sleep now, Sleep in (5, 15, 30, 60 min), Wake in
(30 min, 1, 2, 8 h) and Restart. Held for 10 s, Power cuts the power (the
emergency path of `power.c`; it used to be 4 s too, and on battery it switched
the device off before the menu reached the glass). The schedules are kernel
commands, so they hold with the menu closed:

```sh
echo 'sleepin 900' > /dev/power    # go to sleep in 15 min (once); off cancels
echo 'wakein 7200' > /dev/power    # wake up in 2 h, whatever sleeps come between
```

With `wm/power -d` running, the kernel does not sleep by itself on a short
press, an autosleep or a `sleepin`: it says `sleep` on `/dev/powerkey`,
and wm/power covers the screen with the sleep screen (the InfernoOS emblem,
a flame around a serif I in a ring with nodes, over INFERNO OS and SLEEPING)
in the theme's colours: ink on paper, or paper on ink with
`sleepscreen=dark` (Virgil, Sleep screen). The picture is one mask per
scale in the panel's 4 tones (`/icons/sleep-<k>.bit`, drawn by
`scripts/sleepscreen.py`), so the edges are smooth; the grey full refresh
(`clean`) shows the 4 tones. The e-ink keeps the picture on the glass
while the device sleeps.

The device does not sleep with the old screen on the glass, which looks like
a hang:

| What goes wrong | What wm/power does |
|---|---|
| the panel is late (a refresh before this one, the CPU taken) | waits for it: `echo 'shown 20000' > /dev/epdctl` returns when all that was drawn is on the glass, or an error after 20 s |
| a refresh fails | the driver tries again, inside the same wait |
| 20 s went by, or the panel was given up | sleeps all the same, to save the battery |
| no memory for the window (96 KB at 2x, 384 KB at 1x) | a small window, "Sleeping", in the middle of the old screen (8 KB, 31 KB at 1x) |
| no memory for that either | `echo 'blank 1' > /dev/epdctl`: the kernel leaves the glass white in this sleep, with no memory, and the wake brings the screen back |

wm/power appends a `sleep` line before and a `woke` line after each sleep
to `/data/sleeplog` (with the `/dev/power` line; it starts over past 8 KB):
a `sleep` with no `woke` after it is a wake that never came. The `sleep` line
ends with what the glass shows: `screen=full`, `notice` or `blank`, with
`-not-shown` after it when the panel did not confirm it.

### Autosleep

`autosleep N` puts the device to sleep after N seconds (at least 10)
without user input: touch events, button events or console keystrokes. A
screen that keeps redrawing (a clock, a log) does not count as input.
Autosleep does nothing:

- on external power (the gauge says charging, full or idle): the battery is
  what sleep saves, and the USB console would go quiet;
- in the first minute after boot;
- while a sleep is already in progress;
- while a system update is being written, or a trial boot waits for its
  `confirm` (`echo sleep` is refused too).

A sleep that is refused, or that the chip rejects, is tried again after
another N seconds without input.

Anything that has to keep running (a 9P export, a Cloudflare tunnel, a long
copy) stops while the device sleeps and resumes after it: the network
connections may have timed out by then. Autosleep is off by default.

### At boot

The kernel reads nothing at boot. `autosleep=`, `sleepmode=`, `sleepio=` and
`powerkey=` in `/data/config` ([settings.md](settings.md)) are written to
`/dev/power` by sysinit, after the profile. There is no `sleep` setting: the
boot never puts the device to sleep.

```sh
echo 'autosleep=300' >> /data/config
```

## The three modes

| | `xtal` (default) | `pll` | `full` |
|---|---|---|---|
| CPU clock during the sleep | XTAL, stalled | PLL, 80 MHz, stalled | XTAL, stalled |
| BBPLL and XTAL | forced on | forced on | off |
| digital LDO in sleep | 1.10 V | 1.10 V | sleep level (`RTC_CNTL_DBIAS_SLP`) |
| wake path | back to PLL, no recalibration | nothing to restart | BBPLL power-up, calibration on the analog I2C bus, back to PLL |
| SYSTIMER during the sleep | may keep counting | may keep counting | stops |
| expected current | higher | higher | the datasheet's light sleep |

`full` is what ESP-IDF's `esp_light_sleep_start` does on the S3. `pll`
was the first default: it keeps the CPU on the PLL, and on silicon
(sleep-r2) it went to sleep and never came back, not even by the timer.
IDF always moves the CPU to the XTAL before the sleep, so `xtal` does that
and nothing else: the PLL stays on and the CPU goes back to it at wake. It
is the default until silicon shows which mode holds. The wake line in
`full` mode says `pll ok` when the BBPLL calibration finished (or
`PLL CAL TIMEOUT` when it did not).

## How it works

`lightsleep()` in `sleep.c`:

1. waits up to 3 s for the buttons to be released (the press that asked
   for the sleep would wake it at once);
2. lets the board quiet its devices (`boardsleepprep`): the GT911 is put to
   sleep, the e-ink driver finishes any refresh in progress, powers the
   panel's high voltage down and keeps the SPI bus until the wake;
   Then `devsquiet` stops what would go on by itself, in the reverse of the
   order it was registered (`sleephook` in `sleep.c`): the microphone, the
   Bluetooth controller (`HCI_Reset`; whoever had `/dev/hci` open gets
   `hci: the device slept; open it again`) and the Wi-Fi, which leaves the
   network. After the wake the microphone goes on, and the Wi-Fi joins the
   same network again, without keeping the wake waiting. `sleep stop` in the
   Wi-Fi's ctl file also stops the driver (`esp_wifi_stop`); the default is
   `sleep leave`. Last of all the radio's PHY is turned off (registers
   saved, RF closed, as modem sleep does between beacons) and it is the
   first thing back at the wake; `sleep idle` leaves the PHY as it was;
3. calibrates the RTC slow clock (RC, ~136 kHz, ±5 %) against the 16 MHz
   SYSTIMER over 20 ms;
4. goes down to 80 MHz if a profile had it at 160 or 240 (`cpuset`);
5. at `splhi`: arms the wake pins (digital GPIO and RTC IO, low level, as
   IDF's `gpio_wakeup_enable`), programs the RTC power state machine the
   way `rtc_sleep_init` + `rtc_sleep_low_init` do (digital domain, RTC
   peripherals and VDD_SDIO kept on, so the PSRAM keeps the heap; RC 8 MHz
   off) and the RTC timer;
6. switches to a DRAM stack and runs `sleepcore()` from IRAM: suspends the
   I and D caches (nothing may touch flash or PSRAM from there), in `full`
   moves the CPU to XTAL and powers the BBPLL down, sets `SLEEP_EN` and
   waits for the wake or reject interrupt (the CPU stalls inside that
   loop), in `full` brings the BBPLL back and returns to PLL, resumes the
   caches;
7. restores the pins and the clock registers, adds the time slept (from
   the RTC timer) to `m->ticks`, so `Sys->millisec`, `/dev/time` and every
   `tsleep` that expired during the sleep are right, then `splx`;
8. restores the CPU frequency and lets the board wake its devices
   (`boardsleepdone`).

The GPIOs keep their levels in light sleep, so the power latch (GPIO45/46),
the panel and touch rails and the charger enable stay as they were.

## Status and what to measure

Silicon so far (sleep-r3, on USB, `saver` profile): `xtal` and `full` sleep
and wake by the timer (9.98 to 10.00 s for `sleep 10`, `pll ok` in
`full`), Power wakes it (64 s asleep), no reject, no hang. `pll` slept and
never woke (sleep-r2). The touch was dead after a wake with the INT pulse;
the full rearm on resume brought it back. Still open: touch after a Power
wake, the waking Power press not toggling the keyboard, taps on the glass
during the sleep, current on battery, autosleep, and the step down from
240 MHz.


Built and run in QEMU (which does not model the sleep: the request comes
back as `nosleep` and the rest of the path runs; `scripts/sleeptest-qemu.py`
makes each step of it fail, see [`stability.md`](stability.md#light-sleep-and-battery-146)).
On silicon, to check:

- first, `echo 'sleepio none' > /dev/power; echo 'sleep 10' > /dev/power`:
  a timer-only sleep must not be rejected (if it is, the problem is not the
  pins); then `sleepio gpio`, `rtc` and `both` with `sleep 10`, noting the
  `sleep: diag` line of any reject;

- `echo sleep > /dev/power` on battery, wake with each button; the screen
  and the shell must be where they were, and the waking press must not
  open the menu;
- a few hundred touches on the glass while asleep must not wake it, and
  must not show up after the wake;
- `echo 'sleep 10' > /dev/power`: wakes by `timer` after ~10 s, and
  `date` / the wm clock did not lose those 10 s;
- current on the battery (`cat /dev/battery` before and during, or a meter
  in series) in `xtal` and in `full`;
- `autosleep 60` on battery: sleeps after a minute without input; on USB it
  does not.

- the same with Wi-Fi joined, a BLE scan and a recording going on: they stop
  before the sleep and go on after it. This was compiled with the release
  flags, and only the microphone's part ran in QEMU, which has no radio.

Not done yet: a settings entry for autosleep, a button gesture that puts the
device to sleep, and waking on a schedule for background work.
