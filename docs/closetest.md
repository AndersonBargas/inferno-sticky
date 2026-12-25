# The close test: what an app leaves behind

`scripts/closetest-qemu.py` opens every window program of the Sticky and
ends it over and over in QEMU, the way a finger does: the X of its own
window, then the start menu's `kill` and a tap on the window. After each
time it compares the system with what it was before. The soak test
([`soak.md`](soak.md)) ends its programs with `killgrp` from a shell, so the
code an app runs when it is closed, and what it forgets there, never ran in
a test.

    IDLEGC=1 ./scripts/mksoakimage.sh                      # after build-all.sh
    python3 scripts/closetest-qemu.py                      # the image's own programs
    python3 scripts/closetest-qemu.py --apps todo,about --rounds 6
    python3 scripts/closetest-qemu.py --nojit

The apps of Virgil's catalog need an image that has them:

    SOAK_APPS="charon chess clock connect4 minesweeper music reversi snake stopwatch tetris" \
        IDLEGC=1 ./scripts/mksoakimage.sh
    python3 scripts/closetest-qemu.py --apps all

`IDLEGC=1` is the collector option of the device's image
([`release.md`](release.md)): the idle collector waits between two rounds.
Without it the collector runs at every idle moment and hides what an app
leaves for it, so the test refuses such a kernel (`--anygc` takes it).

Each app has a QEMU of its own, `--jobs` at a time. Two rounds of an app
take about three minutes. The exit status is 0 for a pass, 1 for a fail and
2 when it could not run; `report.md`, the UART log of each app and a picture
of the screen when something stayed are in `out/closetest/`.

## What it compares

| | from | a fail |
|---|---|---|
| processes | `ps` | a pid that was not there before, or one that is gone |
| windows | `ps`, `/prog/*/fd` | the wm keeps one `Wmsrv` process for each client: one too many is a window nobody can close. The report says who holds `/chan/wmctl` |
| memory | `/dev/memory` | `main`+`heap`+`image`, read once they stopped falling for 12 s, climb more than `--max-slope` KB a round; `/dev/memtags` then names the callers of malloc |
| the log | the console | the errors the soak test looks for (`Broken`, a refused draw, ...) |

Processes are compared by pid, not by name: `ps` shows the module that is
running at that moment, and the same process is `Tkclient` in one reading
and `Todo` in the next.

`todo-kbd` is not an app but a case: Todo ends (`killgrp`, from a shell)
with the keyboard it opened still on the screen. The window must go and the
keyboard must stay, for the test's own shell still takes text (with no such
window left the wm closes it, [`wm-home.md`](wm-home.md)).

`charon` starts the name server (`ndb/cs`) if nobody did, and leaves it
running on purpose. The test allows that one process, once.

## Why a dead window stays

A window lives as long as somebody holds the app's connection to the wm, an
open `/chan/wmctl`. Four ways to hold it were found with this test:

- **A copy of the fd in a program the app started.** `pctl(NEWFD)` in the
  child is not enough when the child still runs a function of the app's own
  module: the module's data stays alive with it, `ctxt` in it, and the
  `Sys->FD` of the connection in that. Spawn the other program's `init`
  directly, `spawn k->init(ctxt, argv)`, and let it do its own
  `pctl(NEWPGRP|NEWFD, ...)`.
- **A reference somewhere else to the `Wmcontext`.** The client puts its
  `connfd` in the same `Wmcontext` that `lib/wmsrv` hands it. Whoever keeps a
  reference to that one keeps the connection.
- **A helper process that outlives the main one**, a timer for instance. The
  X is answered by the main process, so it does nothing any more; the
  menu's `kill` ends the group, helper included.

- **The app's own data, after its last process.** Modules that refer to each
  other (Acme, Charon) are a cycle: no reference count frees them, only the
  collector, and the `Sys->FD` in them stays open until then. So who exits
  lets go of the connection first: `wmctl("exit")` does it in `tkclient` and
  `wmclient`, and Charon's `hangup()` also for its cookie server. When the
  app is killed none of its code runs; for that the kernel collects 2 s after
  the last process of a group is gone, not the usual minute
  (`Exitgcgap`, `os/port/dis.c`). That round runs while the machine is idle:
  with a program that keeps the CPU busy it took half a minute in QEMU.

And one way to lose too much: `tkclient`'s `exit` and the menu's `kill` both
write `killgrp`. An app that never called `pctl(NEWPGRP)` is in the group of
whoever launched it, and takes the shell, or the toolbar, with it.

## Out of memory while opening

Not part of the script; done by hand on a kernel built with `FAULTTEST=1`,
where `echo nomem N > /dev/healthtest` refuses the Nth allocation of the
`main` pool from then on. A program needs 1300 to 2300 of them to open.
Close what is left with its X and compare `ps` as above.

## Limits

- QEMU has no radio and no real panel timing, as in `soak.md`.
- A few rounds show a coarse leak only, a window or a stack, hence 10 KB a
  round. Below that the readings carry the text of the test's own windows
  (the shell's transcript goes from 500 to 600 lines and back, the Log
  has its own limit), about 2 to 4 KB a round, and now and then the 8 KB
  stack of a kernel process that stays for the next use. The soak test,
  over hours, has the finer limit.
- The apps are opened and closed, hardly used: a leak in a page of Virgil or
  in a game is the soak test's to find.
- Tetris and the keyboard cover the start button, so only their own button
  is tried.
- It does not run in CI.
