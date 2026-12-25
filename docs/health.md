# Watchdog, deadlocks, crash record and safe boot

What the ESP32-S3 kernel does when it hangs or crashes, and what it leaves for
the next boot to read. The code is `inferno-os/os/esp32s3/health.c` (`#h`).
Nothing here is written to flash.

## The watchdog

The clock tick (100 Hz) feeds the hardware watchdog of timer group 0 only while
the system makes progress:

| What stops | How it is seen | Limit |
|---|---|---|
| the tick (interrupts masked for good, a dead CPU) | nobody feeds the watchdog; the chip resets by itself | 4 s |
| the scheduler (a process never gives the CPU back) | the console kproc, which runs at every tick or so, does not run | 60 s |
| the Dis VM (the process that holds it never returns) | a Dis process is ready and no step of the VM ends | 60 s |

A step of the VM and a flash sector erased count as progress. The search for
primes of an RSA key, which takes minutes, lets the other processes run between
candidates. A Limbo program that computes for ever is progress too: the VM
shares the time among the programs.

Until the console kproc exists the RTC watchdog bounds the boot, at 120 s. On a
trial boot of an update the same watchdog guards the trial instead, for the
whole deadline ([ota.md](ota.md)).

`halt` is not a hang: it turns the watchdogs off and stays halted, except
in a trial not yet confirmed, which must be able to go back.

## Processes that wait for each other

The watchdog sees a CPU that is held. When processes hold locks (`QLock`,
`RWlock`) and each waits for the lock of another, the CPU is free and
everything above goes on, but those processes never run again. Once a second
the console kproc looks for that (`port/lockstat.c`), among the waits of 10 s or
more:

| What | How it is seen |
|---|---|
| a circle of processes, or one that waits for its own lock | from each wait to who holds the lock, back to the first. Who runs the Dis VM counts as a lock too |
| a lock left behind | whoever took it has ended |

It says so once in the log, and keeps the same lines for after a restart
([below](#deadlocks-after-a-restart)). No process is killed and the chip does not
reset, because the rest of the system may be in use.

```
deadlock: 2 processes wait for each other
deadlock: 9 cross1 waits at 0x42001c14 for lock 0x3fcb40b4, taken by 10 at 0x42001bfc
deadlock: 10 cross2 waits at 0x42001c14 for lock 0x3fcb40d8, taken by 9 at 0x42001bfc
```

`addr2line` (below) turns the addresses into the lines of code that wait and
that took the lock. A circle through the VM also stops the VM, so
the watchdog still resets the chip at 60 s, with the circle already in the log
and in `/dev/crashlog`.

A long wait by itself is not reported: whoever reads the console holds its lock
until somebody types.

## After a crash

A panic, an exception or a stall writes the record, prints it on the console
and resets the chip. After a reset by the watchdog itself, when no code ran at
the end, the next boot makes the record from what the last tick saw.

Crashes are counted in a row. The count goes back to zero after 300 s up, a
clean restart, a power-on, or a boot of another kernel version.

| In a row | The next boot |
|---|---|
| 1 or 2 | is normal; the saved power profile is skipped (`resetok=0`, [power-profiles.md](power-profiles.md)), and so is the radio if the crash was in its start |
| 3 or more | is a **safe boot**: no JIT, no radio, `sysinit` does not apply `/data/config`, `wmstart` starts no service |
| 6 or more | is a safe boot that first waits 10 minutes |

To leave a safe boot, restart after fixing the cause. A crash in a trial boot
resets as any other, and the bootloader goes back to the old slot at once.

## Deadlocks after a restart

Whoever finds the machine stuck restarts it, and that is no crash: there is no
crash record. So the reports of a boot go to a record of their own in the RTC
memory, before they are printed. The next boot says

```
health: deadlocks in the last boot: 1 (/dev/crashlog)
```

and `/dev/crashlog` has them, after the crash if there was one too:

```
deadlocks: 1
when: the last boot
kernel: inferno 4e
at 14210 ms: 2 processes wait for each other
9 cross1 waits at 0x42001c14 for lock 0x3fcb40b4, taken by 10 at 0x42001bfc
10 cross2 waits at 0x42001c14 for lock 0x3fcb40d8, taken by 9 at 0x42001bfc
```

`when` is `this boot`, `the last boot` or `an earlier boot`. The record holds the
first 12 waits of a boot and says how many more there were. It stays until
a later boot has a deadlock of its own, or the power goes. A deadlock does not count
toward the safe boot.

## The files

`/dev/health`, one line of `key=value` per subject:

```
boot=normal crashes=0 crash=none reset=0x1 cause='power on' uptime=3044ms
watchdog=on tick=4000 stall=60000 slow=0 schedage=10 schedmax=120
vm=idle vmage=10 vmmax=40 steps=10
procs=6/64 qlocked=0 stackfree=2808 stackproc='kdemoproc' deadlog=none deadlocks=0
sram=49248/167936 psram=1890144/8257536
```

- `boot` is `normal` or `safe`; `crashes`, how many in a row; `crash`, whether
  there is a record: `none`, `last` (the last boot ended in it) or `old`.
- `schedage` and `vmage` are the ms since the last progress, `schedmax` and
  `vmmax` the worst of this boot, `slow` how many times the scheduler went over 5 s.
- `qlocked` is how many processes wait for a lock at this moment, and
  `deadlocks` how many deadlocks were reported since the boot; `deadlog` is
  whether `/dev/crashlog` has any: `none`, `this` boot, `last` or `old`; `stackfree` the least kernel
  stack that any live process has left untouched, and `stackproc` which one.

`/dev/crashlog` is the last crash record, and then the deadlocks; empty if there
is neither. The crash record has the kind of crash,
the kernel version it happened in, message, uptime, process, pc, registers, up
to 12 code addresses found on the stack, the age of the last progress and the
critical operation under way (an erase of the flash). It has addresses and
registers, so only the owner reads it. It holds no other memory contents.
Resolve the addresses with the `kernel.elf` of that version:

```sh
xtensa-esp32s3-elf-addr2line -fe out/reterminal-sticky/kernel.elf 0x42002896
```

`/dev/stackstat` has a line per process: pid, name, size of the kernel stack and
how much of it was never used: what is left of the last column of `/dev/kprocs`,
on every board. An overflow panics with the name of the process
([stability.md](stability.md)), and so is recorded too.

`/dev/lockstat` has a line per process that waits for a lock or for the Dis VM:
pid, name, ms waiting, where, for what, pid of who holds it, where that one took
it, and `alive`, `waits` (it waits too), `deadlock`, `ended` or `unknown`. It is
the place to look when a program does not answer and nothing was reported. Only
the owner reads it.

Both records are of fixed size, in RTC memory. They outlive a reset, not a
power loss.

## Limits

- A crash in the first moments of `main`, before `healthinit`, is not counted
  toward the safe boot. The boot watchdog still resets it.
- After a hang with interrupts masked, the pc is that of the last tick, up to
  10 ms before. The ROM prints the exact one (`Saved PC`) on the UART.
- A deadlock is seen only through `QLock` and `RWlock`. A process that sleeps
  for a pipe, a channel or a 9P reply that never comes is not: nobody knows who
  should wake it. Nor is a writer that waits for more than one reader.
- A deadlock is seen after 10 s. If the machine is restarted before that, nothing
  is kept.
- The stack addresses are every word that looks like code, not a true backtrace.

## Tests

`scripts/healthtest-qemu.py` runs the `FAULTTEST=1` image (`/dev/healthtest`,
never in a release) in QEMU, in CI: panic, exception, stack overflow (a broken guard, and recursion without end), CPU held with and
without interrupts, VM held, a long operation that is healthy, the garbage
collector beside a busy program, `halt`, crashes
in a row up to the safe boot, six deadlocks and their record after a restart, locks held for long that are not one, the way out of it, and a crash in an OTA trial.
Stock QEMU does not reset the chip on this watchdog: `qemu/patches/0005` does.

**Still to be checked on the board:** that the RTC memory survives each kind of
reset, the reset by the real watchdogs, the watchdog across light sleep, and
the radio. QEMU does not model the RTC watchdog, so the 120 s limit of the boot
has not been tested at all.
