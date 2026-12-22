# Stability audit

What the audits of the "Stability & Hardening" milestone found in the
kernel, what changed, and how each case is reproduced. Everything here ran
in QEMU or on the host; what needs the device is in
[What needs the device](#what-needs-the-device).

## Scheduler, kernel processes and locks (#144)

| Found | Effect | Now |
|---|---|---|
| `lock()` raised the priority after the test-and-set | a clock tick in between could switch to a process of higher priority that wanted the same lock: it spins, is always picked again, and the kernel panics with `lockloop` | the priority goes up first (`port/taslock.c`, `lock` and `canlock`) |
| `error()` with no `waserror()` pending | a jump through `errlab[-1]`, a crash far from the cause | a kernel process ends and says which error it was; the interpreter panics with the message (`port/proc.c`, `nexterror`) |
| a kernel process whose function returned was parked for good | one of the 64 process slots lost each time | it ends with `pexit` and the slot is free again |
| a Tflush that met a request just finished returned with the export locked | the next request panicked with `lockloop` | unlocked (`port/exportfs.c`, `exflushed`) |

`sleep`/`wakeup`/`tsleep`, `swiproc`, the alarm list and `qlock` were read
for lost wakeups and lock order; nothing was found there.

Known limit: when 64 Limbo processes are blocked in system calls at the
same time, the one that needs the 65th kernel process waits for a slot
(`no procs` on the console) and the machine may stop. The kernel's own
helpers no longer get it there (see 9P, below), but a program can.

## Stacks and heap (#145)

- Every kernel stack (8 KB) is filled with a pattern when its process is
  created. The last column of `/dev/kprocs` is the most stack each process
  ever used, in bytes.
- The lowest four words are a guard, checked at every switch and every clock
  tick. An overflow panics with the name of the process
  (`kernel stack overflow: 12 dis …`). There is no lock and no allocation,
  so it is on in every build. An overflow that jumps over the 16 bytes
  without writing to them is not seen.
- The 16 KB boot stack, where the scheduler runs, is not covered.
- `poolaudit` (`port/alloc.c`) walks every heap block and names the first
  broken header. It holds the pool lock for the whole walk, so only the
  fault-test image runs it.

## Light sleep (#146)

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

## Tests

| Command | Where | Covers |
|---|---|---|
| `scripts/faulttest-qemu.sh` | QEMU, image with `FAULTTEST=1` | `kerntest` (`port/faulttest.c`): the lock window, kernel processes ending by mistake, stack mark and guard, a broken heap header. `styxfault` (`appl/test/styxfault.b`): broken 9P peers on both sides |
| `scripts/test-bus.sh` | host | `i2c.c`, `touch.c` and `sd.c` against simulated slaves and a simulated card |

Both run in CI. Given the previous drivers (`SDC=`, `I2CC=`, `TOUCHC=`),
`test-bus.sh` fails, and so do `styxfault` with the previous 9P code and the
lock test with the previous order.

The sleep changes have no automatic test: QEMU never enters light sleep. A
requested `sleep 2` was run there by hand and gave everything back.

## What needs the device

- Sleep and wake with Wi-Fi, Bluetooth and the microphone in use: sleep.c
  does not stop them first.
- Brownout: the detector is not turned on by the kernel, and at 2 % of
  battery there is only a warning, no orderly power-off.
- The recovery of the touch, the sensors and the card with real faults.
- The stack marks in long use, with Wi-Fi on.
