# Documentation

This directory holds the design and engineering record of the Inferno port to
the Seeed reTerminal Sticky. Start with the [project README](../README.md) for
what the port is, how to build it and how to run it in QEMU.

## Language

The long documents were written in Portuguese during development and are kept
that way as a historical record. Each one starts with an **English summary**:
that summary is the reference for the document's content and decisions, while
the body preserves the round-by-round detail and measurements. The shorter notes
are translated; see the "Language" column below.

## Index

| Document | Covers | Language |
|---|---|---|
| [`port-plan.md`](port-plan.md) | The main engineering log: the original port plan, then every bring-up round (§10–§89) — kernel, ABI, PSRAM, e-ink, touch, WiFi shim, Mesa integration, filesystems, measurements and dead ends. The `§NN` references used across the source and other docs point here. | English summary; body pt-BR |
| [`wm-home.md`](wm-home.md) | The window system as the Sticky's home: boot straight into `wm` (the vt is gone), the toolbar's tray (clock and status icons) and keyboard button, `wm/keyboard` (pages, docking, e-ink rules), Virgil the control panel (tiles and pages for the finger), the time zones, the network brought up at boot, and the themes (Paradiso 1-bit default, Purgatorio, Inferno) with the kernel's Tk 1-bit mode and `/dev/theme`. | English |
| [`chess.md`](chess.md) | `wm/chess`, the chess app of the Virgil catalog: why TinyPawn (searchless transformer, MIT) over TinyChess, the Limbo port of its engine and how close it is to the C engine (138 of 139 positions pick the same move), and the window made in the house style. | English |
| [`qemu-display.md`](qemu-display.md) | The QEMU SSD1677 panel and GT911 touch emulation: how to build and run it, what the device models do, measured results, and their limits. Same `kernel.bin` as the hardware. | English summary; body pt-BR |
| [`ux-design.md`](ux-design.md) | The interaction and UX specification: e-ink latency budget, state model, layout, touch targets, three physical buttons, `wm` chrome, toolbar and anchor applications. Written before Mesa; the `wm` and the button driver cite its sections. | English summary; body pt-BR |
| [`wifi-recon.md`](wifi-recon.md) | Feasibility study of running the Espressif WiFi/BLE blobs inside the kernel: inventories, the 120-slot OS vtable, memory and interrupt cost, alternatives, and the walking skeleton. | English summary; body pt-BR |
| [`ble.md`](ble.md) | Bluetooth LE: the controller shim (`BLE=1`, `#b/hci`), the `blefs` GATT client under `/n/ble`, the `blesim` fake controller, and why there is no A2DP audio. | English |
| [`dis-performance.md`](dis-performance.md) | Dis interpreter cost model and QEMU measurements: the `vmachine()`/`xec()` loop, decode table, GC gate, allocation and syscall costs, the `bench.dis` micro-benchmark and the `DISPROF` instrumentation; what to optimize and what not to. | English summary; body pt-BR |
| [`stickyctl.md`](stickyctl.md) | Driving the device over the USB cable: `scripts/stickyctl.py` taps, types and takes screenshots; the console's touch command, and what it does not test. | English |
| [`monitor.md`](monitor.md) | The emergency monitor on the serial line, for a system that does not answer: how to open it, processes, locks, memory, registers and restart, what silence means, and what it cannot do while the chip sleeps. | English |
| [`epd-measure.md`](epd-measure.md) | Measuring the e-ink refresh: `scripts/epdstats.py` (phases, percentiles, before/after), the `epdbench` drawing workload, and what QEMU can and cannot say. | English |
| [`reterminal-perf.md`](reterminal-perf.md) | Memory-system round: kernel stacks in DRAM (`DRAMSTACK`), bigger caches (`CACHEBIG`), hot code in IRAM (`IRAMHOT`), QIO bootloader (`mkbootloader.sh`); the QEMU gate and the silicon A/B roteiro. | English body; pt-BR summary |
| [`dis-jit.md`](dis-jit.md) | The Dis-to-Xtensa JIT (`comp-xtensa.c`): code in PSRAM executed through the instruction-bus alias, two-pass compiler ported from `comp-arm.c`, nil faults turned into Limbo exceptions, deterministic QEMU measurements. | English summary; body pt-BR |
| [`gc-options.md`](gc-options.md) | How the Dis collector works today (refcount plus an incremental cycle collector) and the five options for this port, with measured costs and a recommended order. | English summary; body pt-BR |
| [`infernode-notes.md`](infernode-notes.md) | Survey of the InferNode fork (JIT, GC fixes, allocator, diagnostics, boundary costs) and which lessons transfer to the ESP32-S3 port. | English summary; body pt-BR |
| [`stability.md`](stability.md) | Stability audit: what was found and fixed in the scheduler, kernel stacks, light sleep, peripheral recovery and 9P, the fault tests, and what still needs the device. | English |
| [`light-sleep.md`](light-sleep.md) | Light sleep: `sleep`, `autosleep` and `sleepmode` in `/dev/power`, the saved values in `/data/config`, what wakes the device (buttons, RTC timer; not the touch screen) and how the sleep is entered and left. | English |
| [`power-profiles.md`](power-profiles.md) | The three energy profiles (80/160/240 MHz, with the core voltage for 240 from eFuse), `/dev/power` and `power=` in `/data/config`, and the settings (Virgil, the one-setting commands). | English |
| [`timesync.md`](timesync.md) | The wall clock from the network: the `timesync` service (SNTP client), a process that sleeps until the next sync; `/chan/timesync`, `ntp=` and `ntpsync=` in `/data/config`, Virgil's Clock tile; the RTC chip holds UTC. | English |
| [`settings.md`](settings.md) | `/data/config`: every setting the next boot applies, in one attrdb file; `sysinit` writes them to the ctl files (the kernel reads no configuration); the WiFi networks in `/data/wifinets`. | English |
| [`streams.md`](streams.md) | Metric streams: `/mnt/streams` (`#Y`), one file per metric (battery, th, imu, mem, cpu) read as timed events, `since`/`last`, the `ctl` commands, batched recording on `/data` and what it costs. | English |
| [`soak.md`](soak.md) | The soak test: hours in QEMU opening and closing programs and Virgil's pages, the memory read at rest after each round, the verdict (growth, processes left over, hangs), the nightly and by-hand CI workflow, and how to use the readings to find a cause. | English |
| [`health.md`](health.md) | The watchdog of normal running, the crash record kept across a reset, the safe boot after crashes in a row, the deadlocks said in the log; `/dev/health`, `/dev/crashlog`, `/dev/stackstat`, `/dev/lockstat`; tests and limits. | English |
| [`datafs.md`](datafs.md) | `/data` and power loss: what each operation leaves after a cut, how the log and `compact` keep it so, a log filled by an older kernel, the tests. | English |
| [`cftunnel.md`](cftunnel.md) | The native Cloudflare Tunnel client (`cftunnel`): TLS 1.3, HTTP/2, HPACK, QUIC and Cap'n Proto in Limbo; usage, ingress, remote 9P access through the tunnel, the QEMU mock-edge tests and limits. | English |
| [`tls.md`](tls.md) | The TLS 1.3 client: ChaCha20-Poly1305 first and AES-GCM in reserve, X25519 and P-256, what each costs, measuring with `tlsbench`, the tests. | English |
| [`release.md`](release.md) | Releases built by CI (`release.yml`, `mkrelease.py`), the files of a release, the web flasher at andersonbargas.com/infernoos, and install (erases `/data`) vs. update (keeps it). | English |
| [`float.md`](float.md) | Floating point: libgcc's Xtensa soft-float assembled for call0, the `Math` module (fdlibm, dtoa), the limbo word-order bug on 64-bit hosts, flash/DRAM cost and timings, and the utilities it enabled (awk, seq, calc, units, fc). | English summary; body pt-BR |
| [`roadmap.md`](roadmap.md) | Phases from the first boot to networking, memory and display; open items and the project's working principles. | English |
| [`limbo-host.md`](limbo-host.md) | Building the Limbo compiler on the host (macOS arm64), generating headers, and cross-compiling `libinterp` for the ESP32-S3. | English |
| [`auth.md`](auth.md) | Authentication, factotum and ndb: what the Keyring/SSL build carries, where keys live, and a step-by-step authenticated, encrypted mount between the Sticky and a hosted Inferno over the serial line (both directions). | English |
| [`9p-resilient.md`](9p-resilient.md) | `mount -R` / `styxlisten -R`: the aan link that keeps a 9P mount (plain or `-C` encrypted) alive across network drops, how it combines with `-P`, its wire format and the QEMU drop tests. | English |
| [`UPSTREAM.md`](UPSTREAM.md) | The exact Inferno 4e base commit this tree is derived from. | n/a |
| [`inferno-os-vs-upstream.patch`](inferno-os-vs-upstream.patch) | Complete diff of `inferno-os/` against the upstream base commit (large; useful for reviewing what the port changed). | n/a |
| [`img/`](img/) | Screenshots of the emulated panel and of the touch flow. | n/a |

## Related material outside this directory

- [`../qemu/README.md`](../qemu/README.md) — QEMU provenance (fork, tag, commit,
  patch checksums) and build requirements.
- [`../inferno-os/os/esp32s3/Makefile`](../inferno-os/os/esp32s3/Makefile) — the
  image flags (`INITMOD`, `EPDPARTIAL`, `WIFI`, `BEAT`, `LATEINIT`, …) documented
  next to their definitions.

## Reading paths

- **Using the port / building it:** project README → `roadmap.md` →
  `limbo-host.md` if you need to rebuild Limbo.
- **Understanding the UI:** `ux-design.md` for the
  interaction rationale → `port-plan.md` §56/§61/§83 for the measurements.
- **Understanding Dis performance / GC:** `dis-performance.md` → `dis-jit.md` → `gc-options.md` → `infernode-notes.md` for the outside comparison; the `DISPROF` knobs are in the Makefile and `scripts/bench.sh` runs the benchmark.
- **Understanding the kernel:** `port-plan.md` §10–§89 in order; the section
  numbers are cited directly from the source comments.
- **Working on the emulator:** `qemu-display.md` → `qemu/README.md` → the
  patches under `qemu/patches/`.
