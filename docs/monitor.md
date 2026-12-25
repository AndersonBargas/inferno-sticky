# The emergency monitor on the serial line

When the Sticky does not answer the touch, the keys or a shell, the monitor
shows what the kernel is doing, through the USB cable:

```sh
./scripts/stickyctl.py -p /dev/cu.usbmodemXXXX monitor 'h; p; l; r'
```

By hand, in any serial terminal at 115200: wait a second, then type Ctrl-_,
`monitor` and Enter. Nothing is echoed until the prompt `mon> ` comes.

It is `os/esp32s3/monitor.c`, opened by the receive interrupt of the UART. It
needs no scheduler, Dis VM, Tk, shell or file system, allocates nothing and
takes no lock that the stopped code may hold.

## Commands

| | |
|---|---|
| `h` | uptime, why the chip started, ms since the scheduler and the Dis VM last made progress, how often it slept and what woke it |
| `p` | the processes: state, priority, CPU time, kernel stack never used; `*` had the CPU |
| `l` | who waits for a lock or the VM, for how long, where, and who has it: `DEADLOCK` in a circle, `ENDED` if the holder is gone |
| `m` | the two memories and the three pools |
| `r` | the registers of what was running, and the code addresses on its stack |
| `s pid` | the code addresses on the stack of a process |
| `c` | closes it: the system goes on from where it stopped |
| `reboot` | restarts at once |

`xtensa-esp32s3-elf-addr2line -fe kernel.elf 0x42002552`, with the `kernel.elf`
of that version, turns an address into a line of code. The stack is every word
that looks like code, not a true backtrace.

It only reads: no command writes memory or shows its contents. Registers may
hold data of the program that ran, as in `/dev/crashlog`. It is in every image;
whoever has the cable can already open a shell and write the flash.

`reboot` is not counted as a crash and leaves no record, so read first. For the
programs it is a power cut: what they had not written is lost
([datafs.md](datafs.md)). In an update still on trial it goes back to the old one.

## While it is open

Everything else stops: programs, touch, panel, radio. The watchdogs of a running
system wait too. After 60 s without a key it closes by itself, so a cable pulled
out does not leave the device stopped. The time spent in it is added to the
clock at the end, so timers that expired meanwhile fire at once. Connections may
have dropped, and a refresh of the panel caught in the middle may be repeated.
Only the deadline of an update on trial keeps running ([ota.md](ota.md)).

## Why it does not open by chance

All of this has to be true:

- a second in which nothing arrived;
- then exactly Ctrl-_, `monitor`, Enter;
- and nothing right behind it.

Text, a paste or a 9P stream (`/dev/eia0`) that has those letters in the middle
does not open it. With no silence before, the kernel says `uart: the monitor
opens after a second of silence`. A wrong line is a bad touch
([stickyctl.md](stickyctl.md)); neither reaches a program. A program that has
`/dev/eia0` open does receive the nine bytes of the sequence.

## When it does not answer

| | The monitor | What to do |
|---|---|---|
| **light sleep** | silent: the CPU is stopped, and the cable does not wake it ([light-sleep.md](light-sleep.md)) | press a button; then `h` says how often it slept and what woke it |
| interrupts off for good | silent for at most 4 s | nothing: the watchdog resets the chip, and `/dev/crashlog` has the record |
| a crash | the kernel is already writing its record | wait for the restart |
| the boot, before the console process | not there yet | the boot watchdog resets after 120 s |
| `halt`, power off, no cable | silent | |

So silence that lasts, with no restart on the console, is a chip that sleeps or
is off. The last line before a sleep is `sleep: ..., wake on buttons`: a log of
the console settles it.

The lines DTR and RTS of the cable can also reset the board, which does not
depend on the kernel; that loses what the monitor would have shown.

## Limits

- It opens from UART0 only, the port of the Sticky's cable, not from the USB of
  the chip itself.
- A process that waits for something other than a lock (a pipe, a 9P reply) shows
  as `Wakeme`: `s pid` says where, not for whom.
- If the kernel's tables are broken, a wrong pointer in them can crash the
  monitor. It is a crash as any other: record and reset.

## Test

`python3 scripts/monitortest-qemu.py` (CI) opens it in a healthy kernel and in
one hung on purpose: the CPU held, a deadlock, a lock left behind, the VM held,
interrupts off. It also sends what must not open it. QEMU does not sleep, so
what this page says of light sleep comes from the code and from
[light-sleep.md](light-sleep.md).

**Still to be checked on the board:** all of it, first of all with the radio on and with the
chip asleep.
