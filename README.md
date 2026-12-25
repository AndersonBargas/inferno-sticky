# Inferno on the Seeed reTerminal Sticky

A port of [Inferno OS](https://inferno-os.org/) 4e to the **Seeed reTerminal
Sticky**, a pocket e-paper terminal built around the **ESP32-S3**.

The Inferno kernel runs **bare-metal** on the SoC: no ESP-IDF and no FreeRTOS at
runtime. ESP-IDF supplies only the second-stage bootloader and the Xtensa
toolchain. On top of the kernel run the Dis virtual machine and the Inferno
window manager (`wm`), which is the init: the Sticky boots straight into it,
with an on-screen keyboard, a status tray, a control panel (Virgil) and a
1-bit theme made for e-ink ([`docs/wm-home.md`](docs/wm-home.md)).

The same `kernel.bin` boots on the device and in QEMU, where the SSD1677 panel
and the GT911 touch controller are emulated at the register/GPIO level.

## What it is

| | |
|---|---|
| SoC | ESP32-S3 (dual-core Xtensa LX7), 160 MHz by default, 80/240 MHz by power profile |
| Memory | 512 KB SRAM + 8 MB octal PSRAM; 32 MB flash (16 MB used by the image) |
| Display | 800×480 4-tone e-ink, **SSD1677** controller (some units ship an SSD2677), SPI2 |
| Touch | **GT911** capacitive controller, bit-banged I²C (SCL=GPIO2, SDA=GPIO3) |
| Sensors | **SHT40** temperature/humidity, **LSM6DS3TR-C** IMU, **PCF8563** RTC |
| Power | **BQ27220** fuel gauge, `74AHC1G79` power-latch flip-flop (GPIO45/46) |
| Input | three physical buttons (Power/AI GPIO4, Up GPIO5, Down GPIO6), passive buzzer (GPIO48) |
| Wireless | ESP32-S3 WiFi/BLE radio (Espressif blobs; work in progress) |

Inferno itself is a distributed operating system from Bell Labs: everything is a
file, namespaces are per-process, and programs are written in Limbo and compiled
to Dis bytecode. This repository contains the whole Inferno 4e source tree plus
the `os/esp32s3` port, the console, the host-side build tools, and the QEMU
device models.

## Memory map

The ESP32-S3 has two working memories: the internal **SRAM** and the external
**PSRAM**. "IRAM" and "DRAM" are not more memories: they are two address
windows onto the same SRAM (IRAM when the CPU fetches code, DRAM when it reads
data). The **flash** holds the kernel code (run in place through the cache),
the root FS and `/data`; it is not RAM. The ROM and the 16 KB of RTC memory are
not used for data.

```
SRAM 512K
├─ cache 96K .............. flash and PSRAM cache
└─ D/IRAM window 416K
   ├─ kernel ~356K ........ IRAM code, .data, .bss, boot stack (fixed)
   └─ bank 0: ~60K ─┐
                    ├──► xalloc (one allocator over both banks)
PSRAM 8192K         │         │
├─ framebuffer 400K │         ├─► pool main   kernel: Dis code, Prog, channels...
└─ bank 1: 7792K ───┘         ├─► pool heap   Limbo objects, garbage-collected
                              ├─► pool image  draw/wm images (cap 2 MB)
                              └─► directly: Proc, kproc stacks
```

`xalloc` joins the two banks into one allocator. The three Inferno pools ask
it for chunks (64 KB for main and heap, 16 KB for image) and split those
chunks among their own blocks, so a pool is not tied to one memory. Plain
`xalloc` hands out PSRAM first; kernel stacks ask for SRAM first because it is
faster.

How the numbers add up (one reading of the QEMU image with `wm`, acme and
Memory open):

| where | reading | meaning |
|---|---|---|
| `/dev/memstat` | `sram 41/60K kernel 356K` | 41 KB of bank 0 handed out by xalloc; 356 + 60 = the 416 KB window |
| | `psram 1460/7792K fb 400K` | 1460 KB of bank 1 handed out; 400 + 7792 = 8192 KB |
| `wm/memory` | main 776K, heap 230K, image 242K | what each pool has allocated: 1248 KB |

Banks used (41 + 1460 = 1501 KB) minus pools (1248 KB) is about 250 KB: the
Procs and kernel stacks that come straight from xalloc, plus the free space
inside chunks the pools already hold. The 7852K limit that `wm/memory` shows
for main and heap is a cap, not a reservation: both draw on the same PSRAM, so
what is really left is the PSRAM line (7792 − 1460 KB, about 6.3 MB here).

## Status

The port is usable on hardware today: it boots, runs the shell, and drives the
e-ink panel and touch screen well enough to use the glass console as a pocket
terminal.
It is not finished — the list below is deliberately blunt.

### Working

| Area | What works |
|---|---|
| Kernel | boots from flash (entry in IRAM), 100 Hz SYSTIMER tick, level-1 interrupts, windowed-ABI spill/fill, kproc scheduler, alarms, `sleep` |
| Memory | 8 MB octal PSRAM initialised by the kernel itself; one pool over the free internal SRAM and the PSRAM; boots on DRAM alone if PSRAM fails; `/dev/memstat` (`sram 33/56K kernel 360K`, `psram 973/7792K fb 400K`) and the `ram=`/`psram=` fields of `beat:` show used/total of each; see [Memory map](#memory-map) |
| Display | SSD1677 800×480, 4 tones, init + grey-full + partial mono updates; SPI2 hardware path with bit-bang fallback |
| Touch | GT911 probe, config, polling and wake; portrait→landscape mapping; verified with a real finger on glass |
| Sensors | `/dev/rtc`, `/dev/th`, `/dev/imu`, `/dev/battery`, `/dev/buzzer`, `/dev/scan`, `/dev/i2cctl` (text interface) |
| SD / buzzer | `/dev/sd0data` (microSD, with `disk/kfs` and `dossrv`), buzzer on the LEDC; see [`docs/sd-buzzer.md`](docs/sd-buzzer.md) |
| Microphone | `/dev/mic` (PDM on I2S0 + GDMA, 16 kHz 16-bit mono PCM) and the `mic` command (record or show the level); see [`docs/microphone.md`](docs/microphone.md) |
| 9P | `mount`/`export` over the USB-C serial (`/dev/eia0`, RX by interrupt); see [`docs/9p-serial.md`](docs/9p-serial.md) |
| IP stack | Inferno's `/net` (IPv4/IPv6, TCP, UDP, ICMP, ARP, DHCP, `dial`/`listen`); tested in QEMU on its `open_eth` card, including 9P over TCP both ways, and `mount -R`/`styxlisten -R`, which survive the network dropping and coming back ([`docs/9p-resilient.md`](docs/9p-resilient.md)); the radio is not wired to it yet; see [`docs/network.md`](docs/network.md) |
| Discovery | `ndb/mdns`: mDNS/DNS-SD responder and querier; `<sysname>.local` names resolve through `ndb/cs`, `_styx._tcp` services are published and browsed through `/net/mdns`, and found services can feed `ndb/registry`; works with Bonjour and Avahi; tested in QEMU on a tap bridge; see [`docs/mdns.md`](docs/mdns.md) |
| Security | `Keyring`, SSL (`#D`), `/dev/random`, `auth/*`, `factotum` and `ndb`; authenticated, encrypted `mount -k -C rc4_256` and `export -k` between Inferno nodes; see [`docs/auth.md`](docs/auth.md) |
| Remote screen | `cpu` service (`auxi/rstyxd`, `sh /lib/cpusrv`): the Sticky's `wm` runs on the Sticky and draws on another Inferno's screen (an `emu` on a Mac in full screen), with classic certificate authentication; tested in QEMU at 1920x1080; see [`docs/cpu.md`](docs/cpu.md) |
| Cloudflare Tunnel | `cftunnel`, a native `cloudflared`, installed from Virgil as a service (Virgil → Services): TLS 1.3, HTTP/2 and QUIC in Limbo; serves HTTP, WebSocket (`cloudflared access tcp/ssh`) and TCP origins through the edge; tested in QEMU against a mock edge; see [`docs/cftunnel.md`](docs/cftunnel.md) |
| Web browser | `charon` in the wm menu: HTTPS with TLS 1.3 and Mozilla's roots, gzip/deflate and chunked bodies, HTTPS through a `CONNECT` proxy; HTML5 elements and a small CSS engine (selectors, cascade, `@media`, `display: none`, fonts, colors), no JavaScript; tested in QEMU; see [`docs/charon.md`](docs/charon.md) |
| Power | U3 power latch armed on battery; three energy profiles (`saver` 80 MHz, `balanced` 160 MHz, `performance` 240 MHz) switched at runtime through `/dev/power` and kept as `power=` in `/data/config`; see [`docs/power-profiles.md`](docs/power-profiles.md). Light sleep (`echo sleep > /dev/power`, `autosleep N`): the buttons and the RTC timer wake it, the touch screen does not; timer and Power wake checked on silicon, current not yet measured; see [`docs/light-sleep.md`](docs/light-sleep.md) |
| Floating point | Dis `real` (double) through libgcc's Xtensa soft-float built for call0, the `Math` module (fdlibm, dtoa, `%g` in print); awk, seq, calc, units and fc in the rootfs; `floattest` checks it; see [`docs/float.md`](docs/float.md) |
| Settings | `wm/virgil`, the control panel (toolbar menu, or a tap on the tray), with finger-sized tiles and pages: theme, screen scale, power profile, charger, sound, time zone, about. One short command per setting, saved in `/data`: `power`, `charge` (charger on/off, for a Sticky that lives on USB), `scale`, `sound` ([docs/wm-home.md](docs/wm-home.md), [docs/power-profiles.md](docs/power-profiles.md)) |
| Updates | over the air with A/B slots (kernel + root FS as a pair) and rollback by the IDF bootloader: `/dev/ota`, `/dev/otactl`, `/dev/otakernel`, `/dev/otarootfs`; a trial boot that is not confirmed goes back to the old slot; see [`docs/ota.md`](docs/ota.md) |
| Health | a watchdog fed only while the scheduler and the Dis VM make progress; panics, exceptions and stalls leave a record that survives the reset, and three crashes in a row lead to a safe boot; processes that wait for each other are said in the log; `/dev/health`, `/dev/crashlog`, `/dev/stackstat`, `/dev/lockstat`; tested in QEMU, not yet on the board; see [`docs/health.md`](docs/health.md) |
| Storage | `/tmp` RAM file system; persistent `/data` log-structured FS on its own flash partition; settings in one attrdb file, `/data/config`, applied by `sysinit` at boot (the kernel reads none; [`docs/settings.md`](docs/settings.md)); per-unit network database at `/data/lib/ndb/local` |
| Home | `/dis/wm/wmstart.dis` is the init: the boot lands on the `wm` desktop. The toolbar has the start menu, an on-screen keyboard (`wm/keyboard`: letters, shell symbols, navigation and pt-BR accents, docked so maximised windows shrink above it) and a tray with the clock and status icons that only appear when relevant. Three themes: Paradiso (1 bit, the default), Purgatorio (4 tones) and Inferno (stock); see [`docs/wm-home.md`](docs/wm-home.md) |
| QEMU | full-fidelity SSD1677 panel and GT911 touch emulation; **the same `kernel.bin`** as the hardware, plus scripted taps and screenshots |

### Not working yet

| Area | State |
|---|---|
| WiFi | the RTOS shim is complete enough to run the blob: 120-slot OS vtable, minimum blob link, PHY/clock path, a real `ppTask`/ets-timer kproc and genuinely blocking slots (`WIFI=3`). The radio still does not associate: on silicon `start` reaches the PHY and stops after `_event_post`/`chm_init`, so there is no scan and no connect. |
| BLE | controller shim (`BLE=1`): Espressif's LE controller as `#b/hci`, plain HCI; `blefs` in Limbo serves scan, connect and GATT (read, write, notify) under `/n/ble`; tested end to end in QEMU against the `blesim` fake controller, not yet on the board. No A2DP: the S3 has no Bluetooth Classic. See [`docs/ble.md`](docs/ble.md) |
| Rotation / scale | fixed 800×480; DPI scale and runtime rotation are not implemented |
| Power robustness | with the battery empty it warns and powers off in order ([`docs/stability.md`](docs/stability.md)), tested with a simulated gauge only; no brownout detector; light sleep is new and still has to be checked on silicon ([`docs/light-sleep.md`](docs/light-sleep.md)) |

The development log with measurements for every round is in
[`docs/port-plan.md`](docs/port-plan.md); the phases still open are in
[`docs/roadmap.md`](docs/roadmap.md).

## Build (host)

The quickest path is the pinned Docker image that CI uses: it builds Limbo
from source, the interpreter headers, every `.dis`, the IDF bootloader and
both boards' kernels and flash images, on Linux or macOS:

```sh
./scripts/docker-build.sh     # -> out/<board>/{kernel.bin,rootfs.img,flash.bin}
./scripts/check-tree.sh       # regenerated .dis / root FS tables == committed
```

See [`docs/build.md`](docs/build.md) for what CI checks and how to set up
the same environment without Docker. The native workflow follows.

The build needs the ESP-IDF v5.5.6 tree and its Xtensa toolchain **inside the
workspace** (both are git-ignored, ~4 GB). Only the bootloader comes from
ESP-IDF; the kernel is linked by its own Makefile.

Host prerequisites: macOS arm64 or Linux x86-64, Python 3, `make`, and ESP-IDF
v5.5.6. The QEMU build additionally needs `glib`, `pixman`, `sdl2`, `libgcrypt`,
`ninja`, `meson` and `pkg-config`.

```sh
# one-time: ESP-IDF and its tools inside the workspace
git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git esp-idf
IDF_TOOLS_PATH=$PWD/.espressif ./esp-idf/install.sh esp32s3

# every shell that builds or flashes
. ./scripts/env.sh

# one-time: the second-stage bootloader (reused by the port)
cd esp-idf/examples/get-started/hello_world
idf.py set-target esp32s3 && idf.py build
cd -
```

Build the kernel:

```sh
cd inferno-os/os/reterminal-sticky
make rootfs      # regenerate the root FS tables (after changing rootimg/ or a .dis)
make image       # -> kernel.bin, checked by scripts/ckimage.py
cd -
```

The build runs in the board's directory: `os/esp32s3/` holds the SoC code and
`esp32s3.mk`, and each board is a directory next to it (Inferno style) with
`board.h`, `conf.c` and a two-line `Makefile` that includes
`../esp32s3/esp32s3.mk`. A new ESP32-S3 board is a new directory; `make` in
`os/esp32s3/` still works and forwards to `os/reterminal-sticky/` (or
`BOARD=<dir>`). See [`docs/boards.md`](docs/boards.md) for adding a board.

`make image` alone is enough after a clean checkout: the root FS tables are
already in the tree. Run `make rootfs` whenever `rootimg/` or a Limbo program
changes. `hostbuild/limbo` (the host Limbo compiler) is not vendored; see
[`docs/limbo-host.md`](docs/limbo-host.md) if you need to rebuild it.

Build the flash image and write it to the device:

```sh
./scripts/mkflash.sh    # bootloader + partition table + slot 0 (app + rootfs) -> 16 MB image
# or, with the flash in QIO (bootloader built with CONFIG_ESPTOOLPY_FLASHMODE_QIO):
./scripts/mkbootloader.sh qio && FLASHMODE=qio ./scripts/mkflash.sh
./scripts/flash.sh out/flash-inferno-rootfs.bin /dev/cu.usbmodemXXXX
```

`scripts/flash.sh` writes from offset `0x0` and therefore erases `/data`.
`KEEPDATA=1` writes everything except the `data` partition, so the files in
`/data` survive:

```sh
./scripts/mkbootloader.sh     # once: the bootloader with app rollback
./scripts/mkflash.sh
KEEPDATA=1 ./scripts/flash.sh out/flash-inferno-rootfs.bin /dev/cu.usbmodemXXXX
```

Every merge into `master` that passes CI becomes a release (`v0.2.N`), which
Virgil installs over the air and the browser flashes at
<https://andersonbargas.com/infernoos/>; see [`docs/release.md`](docs/release.md).

After that, updates do not need the cable: the device writes the new kernel
and root FS into its other slot through `/dev/otakernel` and
`/dev/otarootfs`, boots it on trial, and goes back by itself unless the new
system is confirmed. See [`docs/ota.md`](docs/ota.md).

### Build flags

The default image boots the window system (`INITMOD=/dis/wm/wmstart.dis`; if the
`rootfs` partition is refused, the DRAM console FS boots `/dis/sh.dis` on the
UART instead). The delivery image adds:

```sh
cd inferno-os/os/reterminal-sticky
make image EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 \
    BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1
```

| Flag | Effect |
|---|---|
| `INITMOD=/dis/sh.dis` | first Dis module to run (default `/dis/wm/wmstart.dis`, the window system); `sh.dis` is the UART-only shell, `/dis/wm/wm.dis` the bare window manager |
| `EPDPARTIAL=1` | enable partial mono refreshes (one refresh per tap) |
| `EPDFAST=1` | panel bring-up with the minimum waits (short reset pulses, 20-unit rail wait, real-ms BUSY window); the conservative values are the default |
| `WIFI=1` / `WIFI=2` / `WIFI=3` | link the WiFi shim and run its boot test / also call `esp_wifi_init_internal` / also run the Phase C `ppTask`, blocking self-test and scan (with `WIFIPHY=1` on silicon) |
| `WIFIPHY=0/1/2` | no PHY (QEMU) / real `register_chipv7_phy` (silicon) / fake `g_phyFuns` (QEMU) |
| `DISPROF=1` | Dis interpreter profiling: instruction rate and opcode mix (`DISPAIR` adds pairs) |
| `BEAT=1` | kernel heartbeat and stall warnings on the console |
| `KEYRING=0` | leave out `Keyring`/`IPints`/`Crypt`, `devssl`, libsec and libmp (about 71 KB of flash and 33 KB of DRAM); the default is `KEYRING=1` |
| `LATEINIT=1` | initialise touch and sensors after the first frame, off the pixel-critical path |
| `BATGUARD=1` / `BATLOW=n` | low-battery guard: below `n`% (default 15) keep the mono partial and defer the periodic full refresh; the state of charge comes from the BQ27220 cache, never from I2C in the refresh path |
| `IDLEGC=1` | idle GC only when the heap changed and at most once a minute (G3 of [`docs/gc-options.md`](docs/gc-options.md)); on in the delivery image |
| `JIT=0` | boot interpreted. The JIT (Dis modules compiled to Xtensa when they load, `libinterp/comp-xtensa.c`, code in executable PSRAM) is on by default; `echo 0 > /dev/jit` / `echo 1 > /dev/jit` switch it at run time, `2` also logs each module; see [`docs/dis-jit.md`](docs/dis-jit.md) |
| `JITTEST=1` | boot self-test of executable PSRAM (build, run, rewrite and rerun a function) |
| `JITPROF=1` | print the code the JIT generates per module and per Dis opcode; `jitload` compiles a set of modules and `scripts/jitprof.py` sums the log (docs/dis-jit.md §5) |
| `HOTDEC=1` | inline the eight hot Dis address modes in the `xec()` loop (P3 of [`docs/dis-performance.md`](docs/dis-performance.md)); on in the delivery image |
| `TOUCHWAKERETRY=n` | auto-rearm after `n` idle wakes (default 24); `1` forces the rearm path in QEMU for the stall tests |
| `DRAMSTACK=0` | put kernel stacks back in the PSRAM pool (default `1`: stacks come from the internal DRAM while it has room); see [`docs/reterminal-perf.md`](docs/reterminal-perf.md) |
| `CACHEBIG=0` | the old 16 KB I-cache / 32 KB D-cache with 32 B lines (default `1`: 32 KB I-cache, 64 KB D-cache, 64 B data lines) |
| `IRAMHOT=0` | run everything from flash again (default `1`: the Dis loop, decode, heap/GC, the pool allocator and memdraw run from IRAM, list in `iramhot.in`) |
| `MEMTEST=1` | at boot, check `memmove`, `memset` and `memcmp` against byte loops and print the CPU cycles of both (`memtest:` lines); see [`docs/reterminal-perf.md`](docs/reterminal-perf.md) |
| `DRAWTEST=1` | at boot, print the CPU cycles `memimagedraw` takes for letters, fills, copies and pictures (`drawtest:` lines); see [`docs/reterminal-perf.md`](docs/reterminal-perf.md) |
| `CCOUNTDELAY=0` | the old calibrated busy loops for `delay()`/`microdelay()` (default `1`: they wait on the CPU cycle counter, so 1 ms and 1 us are real wherever the code runs; `microdelay(1)` was ~3.75 us before) |
| `IDLEWAIT=0` | spin in the scheduler's idle loop (default `1`: `waiti 0` stops the core until the next interrupt) |
| `PERFDRAW=1` | time `memdraw` against the e-ink flush for every draw and string command, printed in the `perf: desenho` line (default off) |

The Makefile also has knobs for display tuning (`EPDSPI`, `EPDUS`,
`EPDQUIET`, `EPDAREAPCT`), sensors and power (`BQTEST`, `TODTEST`,
`POWERMODE`, `PROFILE`), flash (`FLASHWRTEST`), touch
(`TOUCHTEST`, `TOUCHDIAG`), buttons (`BUTTONSTEST`), interrupt and register
window tests (`IRQTEST`, `WINTEST`). Each one is documented next to its definition in
[`inferno-os/os/esp32s3/esp32s3.mk`](inferno-os/os/esp32s3/esp32s3.mk).

The baseline measured on the former Mesa delivery image (boot stages, CPU,
memory, latency, refresh counts) and the A/B of `IDLEGC`/`HOTDEC` live in
[`docs/baseline.md`](docs/baseline.md). Its harness drove Mesa and left the
tree with it; the Dis benchmark is still `./scripts/bench.sh` (`ICOUNT=2` gives
QEMU a deterministic instruction clock for A/B runs, `JIT=0` runs it interpreted).

## Run in QEMU

The QEMU in `.espressif` does not model the panel or the touch controller, so
the repository carries two small patches against the pinned Espressif QEMU.
Build them once (~10 minutes on Apple Silicon):

```sh
brew install glib pixman sdl2 libgcrypt ninja meson pkg-config   # macOS
./qemu/build.sh                    # clone the pinned tag, apply patches, build, install
```

Then boot the same flash image as the hardware:

```sh
./scripts/run-qemu-display.sh                                    # window + UART
HEADLESS=1 SHOT=out/wm.png ./scripts/run-qemu-display.sh         # no window, PNG
# open a shell from the start menu, the keyboard, and type l s Enter by touch
python3 scripts/qemu-session.py --img out/reterminal-sticky/flash.bin \
  --clicks "28:15,224;31:30,104;45:318,224;55:340,170;58:60,170;61:370,198" \
  --shotat 75 --shot out/wm-ls.png
```

`CLICK=x,y` injects a tap in logical coordinates (400×240; the panel is 2×); the
GT911 model turns the host mouse into a real touch report. The launcher rebuilds
the flash image when `kernel.bin` is newer than it. For a UART-only boot with
the stock QEMU, use `./scripts/runqemu.sh <flash.bin>`.

See [`docs/qemu-display.md`](docs/qemu-display.md) for the emulation details and
the limits (the LUT itself is approximate, so there is no ghosting in QEMU).

## Repository layout

| Path | What it is |
|---|---|
| `inferno-os/` | Inferno 4e source tree (Vita Nuova), with the ESP32-S3 port integrated |
| `inferno-os/os/esp32s3/` | the ESP32-S3 SoC code: startup, traps, clock, UART, PSRAM/MMU, flash and `/data`, the I²C/GPIO engine, WiFi shim, and `esp32s3.mk`, the build every board includes |
| `inferno-os/os/reterminal-sticky/` | the board, Inferno style: `board.h` (pins, buses, panel geometry), `board.c` (`boardearly`/`boardinit` hooks called by `main.c`), `conf.c` (device table), the board's drivers (SSD1677 panel, GT911 touch, sensors, fuel gauge, buttons, buzzer, power latch, microSD), the root FS tables and the `Makefile` you run; objects and `kernel.bin` land here |
| `inferno-os/os/esp32s3-devkitc/` | a second board: the bare ESP32-S3-DevKitC-1, console only (see [`docs/boards.md`](docs/boards.md)) |
| `inferno-os/os/riscv/`, `os/qemu-rv32/`, `os/esp32s31/` | RISC-V (RV32) kernel: the architecture, a QEMU test machine, and the ESP32-S31, so far on an emulator only (see [`docs/riscv.md`](docs/riscv.md)) |
| `inferno-os/os/metalio-plus/` | Metalio E-Ink4 Plus (ESP32-S31): the e-paper panel, touch, keys, front light, battery and the window system, so far on an emulator only (see [`docs/metalio-plus.md`](docs/metalio-plus.md)) |
| `inferno-os/appl/sticky/` | the Sticky's Limbo programs: the window system as it runs here (`wm/`: wm, toolbar, keyboard, wmstart), Virgil and the settings module (`settings/`), themes and title bars (`lib/`), the one-setting commands (`cmd/`) |
| `inferno-os/libdraw/`, `libinterp/` | Inferno libraries patched for this target (font packs, Dis VM) |
| `rootimg/`, `rootimg-console/` | root FS contents: full image and small console fallback |
| `hostbuild/` | host tools: Limbo compiler, `mkroot.py`, image helpers |
| `qemu/` | SSD1677/GT911 device patches and the QEMU build script |
| `scripts/` | environment, flash, QEMU launcher, image checker |
| `docs/` | engineering log, design documents, QEMU notes (see below) |
| `partitions.csv` | flash partition table (`nvs`, `otadata`, `phy_init`, `ota_0`/`ota_1`, `rootfs0`/`rootfs1`, `data`) |
| `out/` | build artifacts (git-ignored) |

## Documentation

Start at [`docs/README.md`](docs/README.md). The main documents:

| Document | Covers |
|---|---|
| [`docs/port-plan.md`](docs/port-plan.md) | the complete engineering log: every bring-up round, measurements, dead ends and fixes |
| [`docs/qemu-display.md`](docs/qemu-display.md) | SSD1677 and GT911 emulation, how to run, measured results, limits |
| [`docs/ux-design.md`](docs/ux-design.md) | UX decisions for the `wm`: e-ink latency budget, layout, touch targets, buttons |
| [`docs/wifi-recon.md`](docs/wifi-recon.md) | feasibility study of running the Espressif WiFi/BLE blobs inside the kernel |
| [`docs/dis-performance.md`](docs/dis-performance.md) | Dis interpreter cost model, `bench.dis` and the `DISPROF` measurements |
| [`docs/dis-jit.md`](docs/dis-jit.md) | the Dis-to-Xtensa JIT: executable PSRAM, code layout, what is inlined, measurements |
| [`docs/baseline.md`](docs/baseline.md) | the measured baseline: boot stages, CPU/RAM/PSRAM, latency, e-paper, stability and the A/B wins |
| [`docs/gc-options.md`](docs/gc-options.md) | how the Dis collector works here and which GC options are worth it |
| [`docs/infernode-notes.md`](docs/infernode-notes.md) | what the InferNode fork did (JIT, GC, allocator) and what transfers |
| [`docs/roadmap.md`](docs/roadmap.md) | phases, open items and the principles behind them |
| [`docs/release.md`](docs/release.md) | a release for every green merge, the version numbers, the files of a release, and the web flasher (install vs. update that keeps `/data`) |
| [`docs/cftunnel.md`](docs/cftunnel.md) | the Cloudflare Tunnel client: protocol pieces, usage, remote 9P access, tests |
| [`docs/limbo-host.md`](docs/limbo-host.md) | building Limbo on the host and compiling Dis for the target |
| [`docs/UPSTREAM.md`](docs/UPSTREAM.md) | the exact Inferno 4e base commit |

## Roadmap

- **WiFi** — get past the MAC handshake, bring up scan/connect, then export the
  network as a 9P service. BLE afterwards, reusing the same blob shim.
- **Rotation and scale** — runtime portrait/landscape and integer scale for the
  UI, so it is not tied to one panel geometry.
- **Brownout and battery safety** — brownout detector, safe `/data` shutdown,
  and light sleep where it does not hurt the touch latency.
- **Performance** — improve the partial waveform LUT to cut ghosting without a
  full grey flush.
- **Storage** — SD card on the shared SPI bus, and a flash-friendly `/data`
  compaction policy.
- **Network without radio** — 9P over UART/USB as the cheap path, independent
  of the WiFi work.

Wishlist:

- **AOT for the Dis JIT** — compile the modules of the root FS to Xtensa at
  build time and run that code from flash, through the cache: no PSRAM for
  code and no compile time at load. The JIT stays for everything that does
  not come with the build (programs over 9P, updated modules). Needs a
  relocated literal pool in RAM next to the code; see
  [`docs/dis-jit.md`](docs/dis-jit.md) §5.
- **VT100 emulator in wm/sh** — enough of the VT100/ANSI escapes for
  TUI programs (cursor addressing, erase, reverse video), plus a small curses
  in Limbo for writing them.

Longer-term ideas live in [`docs/roadmap.md`](docs/roadmap.md).

## Credits and license

This is a **derived work**, not an official Inferno or Seeed product.

- **Inferno OS 4e** — originally developed at Bell Labs; copyright Lucent
  Technologies, Vita Nuova Limited and Vita Nuova Holdings Limited. The tree is
  distributed under the **MIT license**; see
  [`inferno-os/NOTICE`](inferno-os/NOTICE). Inferno and Limbo are registered
  trademarks of Vita Nuova Holdings Limited.
- **Seeed Studio** — reTerminal Sticky hardware and documentation:
  [hardware overview](https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/).
  The e-ink init sequence follows the
  [MicroPython driver for the Sticky](https://github.com/carlosperate/micropython-reterminal-sticky).
- **SolarOS** ([nilseuropa/solar_os](https://github.com/nilseuropa/solar_os)) —
  board manifest, touch mapping and power-latch behaviour used as hardware
  references.
- **InferNode** ([infernode-os/infernode](https://github.com/infernode-os/infernode))
  and the Inferno-on-microcontrollers work by David Boddie
  ([ports](https://dboddie.github.io/inferno-ports/),
  [paper](https://github.com/dboddie/inferno-cortex-m-paper)) — prior art for
  running Inferno on small targets.
- **QEMU** — the Espressif fork
  ([espressif/qemu](https://github.com/espressif/qemu)), patched here to model
  the panel and touch controller.

### Third-party code and data in this tree and in the images

| what | where | from | licence |
|---|---|---|---|
| Inferno OS 4e | `inferno-os/` | Bell Labs, Lucent, Vita Nuova | MIT ([`inferno-os/NOTICE`](inferno-os/NOTICE)); libmp/libsec: Lucent Public Licence; FreeType: FreeType licence |
| Lucida fonts | `inferno-os/fonts/`, `rootimg/fonts/` | Bigelow & Holmes, via Inferno | redistributable only as part of Inferno or Plan 9 ([`inferno-os/fonts/LICENCE`](inferno-os/fonts/LICENCE)) |
| `cut`, `edit`, `getline`, `esort`, `pipefile`, `localcron`, `newuser`, `history`, `awk`, `seq`; AES-GCM, X25519, P-256/384 in `libinterp/keyring.c`; the shape of `wifi` | `inferno-os/appl/cmd/`, `inferno-os/libinterp/` | [InferNode](https://github.com/infernode-os/infernode) (10dfe7a), Copyright © 2026 NERV Systems | MIT |
| TinyPawn chess engine, ported to Limbo, and its `david.bin` weights (downloaded by the Chess app) | `inferno-os/appl/sticky/chess/` | [Xtardy/tinypawn](https://github.com/Xtardy/tinypawn), Copyright © 2026 Xavier Tardy; model from Deven Joshi's [pawn](https://github.com/d3xvn/pawn) | MIT ([`NOTICE`](inferno-os/appl/sticky/chess/NOTICE)) |
| Second-stage bootloader, WiFi and PHY libraries (`libnet80211`, `libpp`, `libphy`, `libcore`, `libwapi`), PHY init and register data | built and linked from ESP-IDF v5.5.6 (`scripts/mkbootloader.sh`, `os/esp32s3/wifi/`) | [Espressif ESP-IDF](https://github.com/espressif/esp-idf), Copyright Espressif Systems | Apache-2.0 (`esp-idf/LICENSE`, `components/esp_wifi/lib/LICENSE`) |
| Soft-float routines (`ieee754-df.S`, `ieee754-sf.S`, `lib1funcs.S`) | `inferno-os/os/esp32s3/softfp/` | GCC libgcc (Espressif's GCC, tag `esp-14.2.0_20260121`), Copyright Free Software Foundation | GPL-3.0 with the GCC Runtime Library Exception ([`docs/float.md`](docs/float.md)) |
| Web PKI roots | `rootimg/lib/tls/ca.pem` | Mozilla's CA list as shipped by [certifi](https://github.com/certifi/python-certifi) 2026.11.20 | MPL-2.0 |
| Cloudflare roots, and the tunnel protocol (Cap'n Proto interface ids, frames) cftunnel speaks | `apps/cftunnel/ca.pem`, `inferno-os/appl/cmd/cftunnel/` | [cloudflared](https://github.com/cloudflare/cloudflared) (`tlsconfig/cloudflare_ca.go`, `tunnelrpc`), Copyright Cloudflare | Apache-2.0; cftunnel is a new implementation, no cloudflared code is copied |
| Time zones | `rootimg/locale/` | generated from the [IANA tz database](https://www.iana.org/time-zones) (`scripts/mkzones.py`) | public domain |
| Waveform of the e-ink partial refresh | `inferno-os/os/reterminal-sticky/epd.c`, `NOTICE.fastwave` | SolarOS and [Fastwave](https://github.com/bootdsc/Fastwave-Eink-Driver), written again for this driver | Apache-2.0 |
| WPA2/WPA3 supplicant | `inferno-os/os/esp32s3/wifi/wpa.c`, `sae.c` | written for this port after ESP-IDF's `esp_supplicant` and [hostap](https://w1.fi/hostap/)'s wpa_supplicant (behaviour, test vectors) | references only (BSD, Apache-2.0) |
| Panel bring-up | `inferno-os/os/reterminal-sticky/epd.c` | after the [MicroPython driver for the Sticky](https://github.com/carlosperate/micropython-reterminal-sticky) | reference (MIT) |
| `dtoa` | `hostbuild/dtoa-local.c`, `inferno-os/libmath/dtoa.c` | David M. Gay's netlib `dtoa.c`, via Inferno | netlib's permissive terms, as in upstream Inferno |
- The ESP32-S3 port, the console, the drivers and these documents are original work for
  this project. They are released under the same MIT terms as Inferno unless a
  file says otherwise.

The Inferno tree keeps its upstream license and copyright notices. If you
redistribute the firmware or a derived image, keep
[`inferno-os/NOTICE`](inferno-os/NOTICE) and the per-file notices with it.
