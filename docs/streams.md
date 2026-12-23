# Metric streams (`/mnt/streams`)

The Sticky's measurements as timed events, one file per metric, in the
Inferno way: no daemon, no database, just a kernel device (`#Y`,
`os/reterminal-sticky/devstreams.c`) that the boot binds after `/mnt`.
The idea comes from the streams of SolarOS (metrics reported as events,
with a periodic ingestion you turn on for the ones you need, then plot).

```
/mnt/streams/ctl        state of every stream, and the commands
/mnt/streams/battery    pct mV mA mAh C        BQ27220 fuel gauge
/mnt/streams/th         C %                    SHT40
/mnt/streams/imu        ax ay az gx gy gz      LSM6DS3TR-C, g and deg/s
/mnt/streams/mem        sramK psramK           used, as /dev/memstat
/mnt/streams/cpu        busy% MHz vm%          CPU busy, clock, Dis VM busy, since the last sample
```

## CPU use

`busy%` in the `cpu` stream is the core's real use: the kernel times every
`waiti` of the idle loop on the SYSTIMER (`clock.c`, `idlehands`), so
busy = 100 − idle over the window. `vm%` is the older figure, the Dis VM
alone, which misses the kernel processes (the e-ink refresh, touch,
uart, Wi-Fi). The same busy figure is the `cpu=NN%` of the `beat:` line.

`/dev/kprocs` gives the totals and the CPU time of each kernel process,
measured at every process switch:

```
% cat /dev/kprocs
uptime=40726ms idle=20431ms sleep=0ms cpu=47% vm=91%
    1 kdemoproc      Running      2381
    4 uart           Wakeme        378
   10 dis            Wakeme         26
```

Columns: pid, name, state, CPU ms. `sleep` is the time in light sleep.
All the Limbo programs run inside the `dis` processes; `ps` splits those
(10 ms sampling). Time in interrupts and in the scheduler's idle loop
between two `waiti` belongs to no process, so the lines do not add up to
uptime − idle. The cost is two clock reads per idle wait and two per
process switch.

## Reading

A stream gives the samples it keeps in RAM (the last 1440, i.e. 24 h at
one a minute), oldest first, one line per event: the time in epoch
seconds (from the PCF8563 RTC), then the values.

```
% cat /mnt/streams/battery
1766112000 63 3871 -182 472 25.4
1766112060 63 3870 -180 471 25.4
```

Writing to an open stream narrows the next read, which starts over:

| write | the next read gives |
|---|---|
| `since T` | only the events with time after `T` |
| `last N` | only the last `N` events |
| `all` | everything again |

So a graph reads the whole stream once, then on every refresh opens it,
writes `since <last time seen>` and reads only what is new. From the
shell:

```
% {echo 'last 10' >[1=0]; cat} <> /mnt/streams/battery
```

## Control

```
% cat /mnt/streams/ctl
battery period=60 rec=off n=123/1440 err=0 fields=pct mV mA mAh C
th period=0 rec=off n=0/1440 err=0 fields=C %
...
% echo 'th 5m' > /mnt/streams/ctl          # sample th every 5 minutes
% echo 'rec th on' > /mnt/streams/ctl      # also keep it in /data/streams/th
% echo 'th 0' > /mnt/streams/ctl           # stop (the history stays)
% echo 'clear th' > /mnt/streams/ctl       # empty the RAM history
% echo sync > /mnt/streams/ctl             # write pending samples to /data now
```

Periods are seconds, or `90s`, `5m`, `1h`; `0` stops. `err` counts
samples that failed (a sensor missing or an I2C error; in QEMU, which
has no gauge, battery only counts errors).

The kernel saves none of this. What the next boot applies is one
`stream=` entry per stream in `/data/config` ([settings.md](settings.md)),
which sysinit writes to this ctl:

```
stream=battery period=60 rec=on
stream=th period=5m rec=on
```

With nothing saved only `battery` runs, every 60 s, in RAM only.

## Recording on `/data`

With `rec on`, the samples also go, as the same text lines, to
`/data/streams/<name>`. Turning `rec` on (at boot, from `/data/config`)
loads that file back into RAM, so a graph survives a reboot or a dead
battery.

`/data` is an append-only log on the flash (`esp32s3/ramfs.c`): every
write costs a 64-byte record header, and the 1.94 MB log is only
reclaimed by an explicit `echo compact > /data/ctl` (safe to lose power in,
see [`datafs.md`](datafs.md)). So recording is
batched: the lines gather in a 2 KB buffer per stream and go out as one
record when it is full, once an hour, on `sync`, and on every sample
once the battery is at 3% or less while discharging. A power loss loses
at most the last hour of a recorded stream (the RAM history is gone
anyway). Each file is capped at 64 KB and then starts over, like
`/data/batlog`.

For scale, battery every 60 s is about 40 KB of log a day; `th` every
5 min about 5 KB. Keep an eye on `/data/ctl` when several streams record
for weeks.

## Cost

- **CPU and energy**: no kproc and no timer of its own. Sampling rides on
  the kernel beat (`beat.c`, `beathook`, every 5 s in balanced, 10 s in
  saver, 2 s in performance), the hook that already read the battery
  once a minute. A stream that is not due costs one compare. A sample is
  one I2C read (battery reuses the read the battery log made
  that minute, so the battery stream adds no bus traffic) and a few words in RAM. Nothing
  wakes up for readers: they pull.
- **Resolution**: the beat. A period shorter than the beat samples once
  a beat.
- **RAM**: a stream's ring is allocated in PSRAM the first time it
  samples: 1440 × (1 + values) words, 35 KB for battery, 40 KB for imu.
  Streams never turned on cost nothing. A recorded stream adds a 2 KB
  buffer.

## Next

- More streams pushed from the code that already has the value: Wi-Fi
  RSSI from the driver, microphone level (dB) from `pdm.c`.
- Graphs in Virgil's Board page, reading with `since` (the wm thread).
