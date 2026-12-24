# The wall clock from the network: `timesync`

The Sticky has no time of its own until someone gives it one. The kernel
starts its wall clock (`/dev/time`) from the PCF8563 at boot, and that chip
only knows what was last written to it. `timesync`
(`appl/sticky/cmd/timesync.b`) asks an NTP server for the time and writes it
to both:

| file | what |
|---|---|
| `/dev/time` | the kernel's clock: microseconds since 1970, UTC |
| `/dev/rtc` | the PCF8563: `YYYY-MM-DD HH:MM:SS`, in **UTC**, so the next boot starts at the right time before there is a network |

It only asks (SNTP, RFC 4330, one UDP packet each way): the Sticky serves
the time to nobody.

The clock and the chip hold UTC. The time zone (`timezone=`, Virgil's Time
zone) is applied where the time is shown, by `Daytime` and
`/locale/timezone`. A chip that was set by hand to the local time is put
right by the first sync.

## How it runs: a process that sleeps

There is no cron and no polling. `wm/wmstart` starts `timesync` once, next
to `ndb/dns` and `ndb/cs`, when the image has a network card. It makes
`/chan/timesync`, starts one process and returns. That process spends its
life blocked in one `alt`, and three things wake it:

1. its own timer (`Sys->sleep` in a helper process): the next sync is due;
2. a write to `/chan/timesync`: `sync` from Virgil or the shell;
3. the answer of the sync it started (which runs in a worker, so the file
   keeps answering while the network is slow).

Blocked, it uses no CPU and causes no wakeup: the kernel's timer queue runs
it again at the time. This is the Inferno shape for a periodic job: the
"scheduler" is the kernel's sleep, the "event" is a channel, and the job's
control is a file.

Why not `localcron` (it is in the image): cron wakes every minute to look
at its table, which is the opposite of what a battery device wants, and it
schedules by the wall clock, which is the thing that is wrong until
`timesync` has run. `Sys->sleep` counts in the kernel's ticks, not in
`/dev/time`, so a clock that jumps 56 years at the first sync does not
disturb the next one. A generic alarm service only pays when several jobs
have to agree on *when the device wakes from light sleep*; with one job it
would be a process and a protocol more, for nothing.

When it syncs:

- **at start**: at once; while there is no address yet (the WiFi is still
  joining) the sync fails and is tried again in 15 s, 30 s, 1 min, ... up to
  10 min, never later than the period;
- **every `ntpsync=`** after a sync that worked;
- **on `sync`**, whenever asked.

A server that says no (a kiss-o'-death: `RATE`, `DENY`) is asked again only
after 10 min. An answer from before 2025, from a server that is not
synchronised, or that does not carry our own request's timestamp is
dropped.

Light sleep stops the tick that `Sys->sleep` counts, and `sleep.c` adds the
time slept back at the wake: a sync that fell due during a sleep runs when
the device wakes (and waits for the WiFi with the retries above). It never
wakes the device by itself.

## Settings

In `/data/config` ([settings.md](settings.md)), read when the service
starts:

```
ntp=pool.ntp.org      # the server: a name or an address (the default)
ntpsync=6h            # how often (the default)
```

`ntpsync` is a number with `s`, `m`, `h` or `d` (5 minutes at least, 24 days at most: the
pool is a shared, volunteer service), `boot` (once at start, retried until
it works) or `off` (only on `sync`).

Virgil's **Clock** tile shows the last sync, has *Sync now* and the
choices *Every hour*, *6 hours*, *12 hours*, *Once a day*, *Only at start*
and *Off*. A choice is saved as `ntpsync=` and told to the running service.

## `/chan/timesync`

```
; cat /chan/timesync
server pool.ntp.org
every 6h
synced 1797697807        # the last sync, UTC seconds; 0: never
ago 120                  # seconds since it; -1: never
next 21480               # seconds to the next one; -1: none
stratum 2
rtt 45                   # ms
step 3                   # s the clock moved at the last sync
busy 0
error no answer from pool.ntp.org     # only when the last attempt failed

; echo sync > /chan/timesync          # returns when done; an error if it failed
; echo every 1h > /chan/timesync      # until the next boot (Virgil also saves it)
; echo server a.st1.ntp.br > /chan/timesync
```

Each sync leaves one line in the kernel log:

```
timesync: 2026-12-19 16:30:07 UTC from pool.ntp.org (stratum 2, 45 ms, step +3 s)
```

By hand, without the service:

```
; timesync -1 [-d] [server]           # one sync, then exit
```

## Precision

Whole seconds: `/dev/time` keeps its base in seconds, and the PCF8563 too.
The answer is corrected by half the round trip, which is far below that.
Good for a clock on the wall, for file times and for TLS certificates; not
for measuring.

## Tested

In a hosted Inferno (`emu`) against a local SNTP server: the first sync from
1970, the step, the write to a `/dev/rtc`, `every`/`server`/`sync` on the
ctl file, a kiss-o'-death, a reply with the wrong originate timestamp
(dropped, then a timeout), and a server that is silent at start and comes
up later (the retry gets it; `boot` then stops). Not yet on silicon, nor
through the WiFi's DNS.
