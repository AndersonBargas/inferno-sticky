# Stability audit

What the audits of the "Stability & Hardening" milestone found in the
kernel, what changed, and how each case is reproduced. Everything here ran
in QEMU or on the host; what needs the device is in
[What needs the device](#what-needs-the-device).

## Scheduler, kernel processes and locks (#144)

| Found | Effect | Now |
|---|---|---|
| `lock()` raised the priority after the test-and-set | a clock tick in between could switch to a process of higher priority that wanted the same lock: it spins, is always picked again, and the kernel panics with `lockloop` | the priority goes up first (`port/taslock.c`, `lock` and `canlock`) |
| a clock tick that woke a process of higher priority switched to it in the middle of the handler, and the rest ran later with interrupts on, under other ticks | `healthtick()` compared a tick count from before with one from after, saw 2^32 ticks without progress and reset a machine that was working ("scheduler stalled", with a schedage of 0 in `/dev/crashlog`) | the switch waits for the end of the handler (`esp32s3/clock.c`), and `intrdispatch` masks interrupts again after each handler |
| `error()` with no `waserror()` pending | a jump through `errlab[-1]`, a crash far from the cause | a kernel process ends and says which error it was; the interpreter panics with the message (`port/proc.c`, `nexterror`) |
| a kernel process whose function returned was parked for good | a process slot lost each time | it ends with `pexit` and the slot is free again |
| a Tflush that met a request just finished returned with the export locked | the next request panicked with `lockloop` | unlocked (`port/exportfs.c`, `exflushed`) |

`sleep`/`wakeup`/`tsleep`, `swiproc`, the alarm list and `qlock` were read
for lost wakeups and lock order; nothing was found there.

A Limbo process blocked in a system call holds a kernel process. With all of
them held, the last one took the Dis VM with it and nothing ran again (#171).
Now a system call that finds no process to leave the VM to goes on without
giving it away, and the slot of a process that ends goes to the VM first
(`port/dis.c`, `release`; `port/proc.c`). The table has 128 slots with PSRAM.
Interpreters left idle past 8 end, and slots that are free keep at most 8
stacks: a burst of blocked processes gives its memory back.

## Stacks and heap (#145)

- Every kernel stack (8 KB) is filled with a pattern when its process is
  created. The last column of `/dev/kprocs` is the most stack each process
  ever used, in bytes.
- The lowest four words are a guard, checked at every switch and every clock
  tick. An overflow panics with the name of the process
  (`kernel stack overflow: 12 dis …`). There is no lock and no allocation,
  so it is on in every build. An overflow that jumps over the 16 bytes
  without writing to them is not seen.
- The boot stack, where the scheduler runs, has the same pattern, guard and
  mark (the `boot` line of `/dev/stackstat`). It has 12 KB: the pool uses the
  low 4 KB of the 16 KB the linker keeps. 1136 bytes were used in the tests.
- A clock tick that arrives while a process is already being preempted does
  not switch again, so ticks do not pile frames up on a stack. Three nested
  ticks at the bottom of 40 calls took 656 bytes more than none.
- The check costs about 190 ns in QEMU, against 15 us for a process switch
  (about 60 instructions). QEMU does not model the caches; `kerntest` prints
  the figures.
- `poolaudit` (`port/alloc.c`) walks every heap block and names the first
  broken header. It holds the pool lock for the whole walk, so only the
  fault-test image runs it.

## Light sleep and battery (#146)

- The microphone, Bluetooth and Wi-Fi are stopped before the sleep and
  started after it ([`light-sleep.md`](light-sleep.md#how-it-works)).
- With the battery empty the Sticky powers off in order: three readings in a
  row, 10 s apart, discharging, at 3200 mV or less, or at 1 % or less with a
  voltage that agrees (3400 mV or less). `wm/power` shows "Battery empty",
  the devices are stopped, a write to the flash in progress is waited for, and
  the rail goes off. A charger that arrives before that calls it off.
  `echo 'batoff 3300' > /dev/i2cctl` changes the limit and `batoff off` turns
  it off. The decision is alone in `reterminal-sticky/batcrit.c`.
- `sleep` is refused while an update slot is open for writing and during a
  trial boot not yet confirmed: the time slept counts for its deadline.
- An `autosleep` that was refused or rejected waits its whole time before
  trying again. It used to try every second, taking the touch and the panel
  down each time.
- Killing the process that asked for the sleep, while the panel powers off,
  gives the panel's bus and the touch back.

## Peripherals (#147)

| Device | Before | Now |
|---|---|---|
| I2C address that times out | tried once in 256 calls, so a sensor read once a minute took hours to come back; a scan of a stuck bus filled the table and nothing was ever disabled | tried after 1 s, then twice as long each time, up to 60 s; the table keeps the addresses that matter |
| SDA held low by a slave | not looked at before a START; the low line reads as an ACK | clocked out first; if it stays low, a timeout |
| GT911 touch | off until `echo touch > /dev/i2cctl` | tried again after 10 s, up to every 5 min; a finger that was down is lifted. A chip that never answered gets 3 tries |
| RTC, SHT40, IMU | absent at boot, absent until `rescan` | probed again by a read of their file, 5 s to 5 min apart; the IMU is set up again after a failed read |
| microSD | every read failed after the card was taken out and put back, until `echo init` | one new init per request, then the block is repeated |
| microSD exchanged | after an `init`, a file left open wrote on the new card | files opened before fail with `sd: the card was changed` |

Where to look: `/dev/i2cctl` has the last failure of each bus
(`last=0x44/address/timeout@606s`), `back=` (addresses that returned) and
`sdalow=`; `echo touchstats > /dev/i2cctl` has `tries=`, `retry=` and
`back=`; `/dev/sd0ctl` has `back=` and `last=`. The e-ink panel had its own
recovery already ([`wm-eink.md`](wm-eink.md)).

## 9P (#149)

Client side (`port/devmnt.c`):

- Tags go round instead of reusing the one just freed. A reply that came
  twice, or after its Rflush, was taken for the answer to the next request,
  and from there every request got the answer to the one before it.
- An unexpected reply no longer keeps its buffers.
- A reply too short for its header, or an `Rread` whose count wraps, is an
  error.
- A request longer than the connection's message size is an error. Nothing
  was sent, and it waited for ever.
- With no memory for the Tflush the request leaves the queue before it is
  freed.
- Setting up a connection no longer allocates with a spin lock held.

Server side (`port/exportfs.c`):

- One client may have 64 requests waiting; more are refused with
  `too many requests`. Each blocked request takes a kernel process, and the
  exports together leave a quarter of the table alone. Before, 64 blocked
  reads from the network stopped the whole machine.
- Idle helpers past two end, and give their process back.
- A `Twalk` sent before the `Rattach` of its fid gets `no such fid`. It
  could reach a fid with no channel yet.

Killing a program blocked on a silent server sends a Tflush and waits for
its answer, as in Plan 9: until TCP gives up on the connection.

## Out of memory (#149)

An image with `FAULTTEST=1` can refuse any allocation of the kernel
(`echo nomem N > /dev/healthtest`). Refusing each one in turn, during a 9P
mount, while processes and channels are made, and while a cut link comes back:

| Found | Effect | Now |
|---|---|---|
| `isend`/`irecv` took the process off the run queue before the allocation that could fail (`libinterp/xec.c`) | the error went to the next process, and the first stayed in a channel's queue after it was freed: a panic later | allocates first |
| an `alt` over several channels that failed at one of them (`libinterp/alt.c`) | the same | leaves them all, then raises |
| a channel made with only half its memory (`cnewc`) | freed twice, panic | freed once |
| `spawn` with no memory for the stack | a process with no stack on the run queue | the stack comes first (`stackready`) |
| an IP conversation made without its queues (`ip/devip.c`) | the next connection to use it crashed the kernel | not kept |
| an error in the process that reads the network or the UART | it ended: no network, or no console, until the next boot | it drops that packet or key and goes on |
| an error with the TCP lock held (`ip/tcp.c`, `Fsnewcall`) | TCP stopped | the call is dropped |
| a 9P reply with no memory to send it (`port/exportfs.c`) | the client waited for ever | waits for memory |
| `qbread` with no memory; a reply half read (`port/qio.c`, `port/devmnt.c`) | the queue stayed locked; the mount lost its place in the stream | the data goes back in the queue |
| a process of `aan`, or the listener of `styxlisten`, that ended for want of memory | the mount never came back; no more connections | tries again; only that connection is lost |

`allocb` now waits up to 2 s for memory, as `smalloc` does for ever, before
it is an error.

## Connections nobody reads (#149)

Data that arrived and no program has read counts against the limit of
`iallocb`: 1/16 of memory, 489 KB on the Sticky. At the limit every frame is
dropped, and so is what is typed on the console. Each connection was held to
its own window only (128 KB for TCP, 32 KB for UDP), and nothing held them
together: in QEMU, 8 TCP connections or 16 UDP ones that no program read
stopped the network and the console until they were closed. Segments of 48
bytes, each in a block of its own, took over three times what the window
offers, so that 3 connections were enough.

Now (`iallocshare` and `iallocleast` in `port/allocb.c`):

- A connection holds no more than what is left of 3/4 of the limit. One alone
  keeps its whole window; with others unread, each gets half of what the one
  before left.
- One with nothing queued may always take a little, from the last quarter, so
  a program that reads goes on, more slowly, whatever the others hold.
- TCP says so in the window it offers, and opens it as the program reads. No
  data is lost: what does not fit is sent again. UDP drops the datagram.
- Short TCP segments are copied together (`qpassstream` in `port/qio.c`).

The out-of-order queue of TCP counts in the share too.

## Clocks (#151)

A counter that goes round, or a difference that no longer fits an `int`,
shows up only after the machine has been on for long. Kernels built with
`FAULTTEST=1` can start with their clocks a minute before any of these limits,
or take every clock ahead at once (`echo clock 2200 > /dev/healthtest`), as a
screen left alone for 37 minutes does. `scripts/clocktest-qemu.py` does both.

| On for | Limit | Effect | Now |
|---|---|---|---|
| 36 min with no refresh | 2^31 us in an `int` (`epd.c`, `usince`) | the next image waited up to 36 min for the panel to look idle | the difference saturates (#189); `touch.c` did the same sum, and no effect was seen there |
| 71.6 min, and every 71.6 min | 2^32 us (`wifi/osi.c`) | a timer of the Wi-Fi blob due after the wrap never fired, and the blob saw time go back | 64 bits (`clockus64`) |
| 24.8 days | `Sys->millisec` negative (`timesync`) | the time of the next sync read as "none": the clock was not synced again by itself | a flag says whether there is one; a period is at most 24 days |
| 24.8 days | pointer times over 2^31 (`wmlib.b`) | `int string` stops at 2^31-1, so all clicks had the same time; acme would take any two for a double click (read in the code, not reproduced) | the number wraps, as the differences expect |
| 24.8 days since the mount | `dossrv` | wrong dates on files written to a FAT card (read in the code) | the time comes from `/dev/time` |
| 49.7 days | 2^32 ms (`port/devcons.c`) | `/dev/time` went back 49.7 days | the ticks are counted in 64 bits |
| 49.7 days | `ip/`: fragments, addresses put aside, IPv6 lifetimes | compared as absolute times (read in the code) | compared by their difference |
| 497 days | 2^32 ticks (`port/proc.c`, `port/alarm.c`) | `sleep` returned at once, over and over | compared by their difference |

`Sys->millisec` and `/dev/msec` still go round, by definition: a program must
use only their differences, and no value of theirs can mean "none".

## Tests

| Command | Where | Covers |
|---|---|---|
| `scripts/faulttest-qemu.sh` | QEMU, image with `FAULTTEST=1` | `kerntest` (`port/faulttest.c`): the lock window, kernel processes ending by mistake, stack mark and guard, a broken heap header, nested interrupts, a tick that wakes a process, the boot stack, the cost of the check. `procfull`: 200 blocked processes. `memfault`: each allocation refused in turn. `styxfault` (`appl/test/styxfault.b`): broken 9P peers on both sides |
| `scripts/healthtest-qemu.py` | the same image | the watchdog and the crash record, a recursion that overflows its stack ([`health.md`](health.md)) |
| `scripts/clocktest-qemu.py` | the same image, and two of the Sticky | processes asleep, `/dev/time`, `timesync`, the panel, the touch and a Wi-Fi timer while each clock passes its limit |
| `scripts/netdrop/run.py` | QEMU, Sticky image of `scripts/netdrop/build.sh` | 9P mounts over a link that is cut, also with the kernel short of memory ([`9p-resilient.md`](9p-resilient.md#tested-in-qemu)) |
| `scripts/netdrop/hold.py` | QEMU, the same Sticky image | 10 TCP and 24 UDP connections that no program reads: a download beside them, then every byte of the TCP ones |
| `scripts/test-mem.sh` | host | `memmove`, `memset` and `memcmp` against the byte loops they replaced: sizes, alignments, overlaps, the edge of a page. `memtest` (`esp32s3/memtest.c`) does a shorter one in the `FAULTTEST=1` image |
| `scripts/test-bus.sh` | host | `i2c.c`, `touch.c` and `sd.c` against simulated slaves and a simulated card; the decision to power off (`batcrit.c`) |

All run in CI. Given the previous drivers (`SDC=`, `I2CC=`, `TOUCHC=`),
`test-bus.sh` fails, and so do `styxfault` with the previous 9P code and the
lock test with the previous order.

The sleep changes have no automatic test: QEMU never enters light sleep. A
requested `sleep 2` was run there by hand and gave everything back. The
power off was run by hand too, with a simulated gauge (`BQTEST=1`,
`echo 'battest 3100 0 -120' > /dev/i2cctl`): the warning, the devices stopped
and the attempt to cut the rail, which stays on in QEMU.

## What needs the device

- Sleep and wake with Wi-Fi, Bluetooth and the microphone in use. The code
  that stops the radios has never run: QEMU has none.
- The power off with a real battery: whether 3200 mV leaves time for it, and
  whether the rail goes off. The brownout detector is not turned on by the
  kernel.
- The recovery of the touch, the sensors and the card with real faults.
- The stack marks in long use, with Wi-Fi on.
- Wi-Fi connected for more than 72 minutes, across the wrap of the
  microseconds: QEMU has no radio, only the timer was tested.
