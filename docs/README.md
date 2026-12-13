# Documentation

This directory holds the design and engineering record of the Inferno port to
the Seeed reTerminal Sticky. Start with the [project README](../README.md) for
what the port is, how to build it and how to run it in QEMU.

## Language

The long documents were written in Portuguese during development and are kept
that way as a historical record. Each one starts with an **English summary**:
that summary is the reference for the document's content and decisions, while
the body preserves the round-by-round detail and measurements. Shorter notes are
being translated; see the "Language" column below.

## Index

| Document | Covers | Language |
|---|---|---|
| [`port-plan.md`](port-plan.md) | The main engineering log: the original port plan, then every bring-up round (§10–§85) — kernel, ABI, PSRAM, e-ink, touch, WiFi shim, Mesa integration, filesystems, measurements and dead ends. The `§NN` references used across the source and other docs point here. | English summary; body pt-BR |
| [`qemu-display.md`](qemu-display.md) | The QEMU SSD1677 panel and GT911 touch emulation: how to build and run it, what the device models do, measured results, and their limits. Same `kernel.bin` as the hardware. | English summary; body pt-BR |
| [`design-language.md`](design-language.md) | Mesa's visual language: the card model, four tones and the pixel-level "paper rule", grid, typography, components, navigation, identity, and the firmware contract. Supersedes `ux-design.md` where they differ. | English summary; body pt-BR |
| [`ux-design.md`](ux-design.md) | The interaction and UX specification: e-ink latency budget, state model, layout, touch targets, three physical buttons, `wm` chrome, toolbar and anchor applications. Historical — written before Mesa. | English summary; body pt-BR |
| [`wifi-recon.md`](wifi-recon.md) | Feasibility study of running the Espressif WiFi/BLE blobs inside the kernel: inventories, the 120-slot OS vtable, memory and interrupt cost, alternatives, and the walking skeleton. | English summary; body pt-BR |
| [`roadmap.md`](roadmap.md) | Phases from the first boot to networking, memory and display; open items and the project's working principles. | pt-BR (summary in `README.md`) |
| [`limbo-host.md`](limbo-host.md) | Building the Limbo compiler on the host (macOS arm64), generating headers, and cross-compiling `libinterp` for the ESP32-S3. | pt-BR (short) |
| [`UPSTREAM.md`](UPSTREAM.md) | The exact Inferno 4e base commit this tree is derived from. | n/a |
| [`inferno-os-vs-upstream.patch`](inferno-os-vs-upstream.patch) | Complete diff of `inferno-os/` against the upstream base commit (large; useful for reviewing what the port changed). | n/a |
| [`img/`](img/) | Screenshots of the emulated panel and of the touch flow. | n/a |

## Related material outside this directory

- [`../qemu/README.md`](../qemu/README.md) — QEMU provenance (fork, tag, commit,
  patch checksums) and build requirements.
- [`../MERGE.md`](../MERGE.md) — hand-off notes from the parallel development
  sessions (performance, terminal, filesystem); Portuguese, historical.
- [`../inferno-os/os/esp32s3/Makefile`](../inferno-os/os/esp32s3/Makefile) — the
  image flags (`INITMOD`, `EPDPARTIAL`, `WIFI`, `BEAT`, `LATEINIT`, …) documented
  next to their definitions.

## Reading paths

- **Using the port / building it:** project README → `roadmap.md` →
  `limbo-host.md` if you need to rebuild Limbo.
- **Understanding the UI:** `design-language.md` → `ux-design.md` for the
  interaction rationale → `port-plan.md` §56/§61/§83 for the measurements.
- **Understanding the kernel:** `port-plan.md` §10–§85 in order; the section
  numbers are cited directly from the source comments.
- **Working on the emulator:** `qemu-display.md` → `qemu/README.md` → the
  patches under `qemu/patches/`.
