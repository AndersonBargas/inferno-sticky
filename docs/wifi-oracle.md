# The WiFi oracle: diff our bring-up against a working ESP-IDF

## Why

Round P0 (`docs/port-plan.md` §91) ran on the Sticky on 2026-12-16 (master
`e6613336`, `WIFI=3 WIFIPHY=1 WIFIPROF=1 WIFITRACE=1 WIFIINT=1`), with no
fault:

* `esp_wifi_init_internal -> 0`, `set_mode(STA) -> 0`,
  `register_chipv7_phy -> 1`, `phy_wifi_enable_set(1)` ran;
* the modem power-up registers took the values IDF/NuttX write:
  `pwc=0x545010` (FORCE_PD 0, FORCE_PU 1, PD_EN 0), `iso=0xaa805080`
  (FORCE_ISO 0), `rst=0`, `clk=0xfffce7bf`;
* the last trace line is `< 59` (`chm_init`'s timer), then 100% of the
  samples sit in the `hal_init` handshake loop (`0x60033d14`: write bit 1,
  wait for bit 0). `0x60033d14` reads 0 from power-up to 10 s.

So the three deltas that the NuttX study (`docs/nuttx-wifi-ble.md` §7)
found are in, and the MAC still doesn't answer. `0x60033d14` is not in any
public header. The only oracle left is a firmware where the radio works, on
the same board.

## What

* `inferno-os/os/esp32s3/wifi/regdump.h`: one table of register windows:
  RTC_CNTL, SYSCON, SYSTEM, the MAC windows, WDEV, and two blocks that
  `hal_mac.o` touches (`0x6001c8xx`, `0x600298xx`).
* The Inferno shim prints them (`wifi_regdump`) at `pos-powerup`,
  `pre-start`, `pos-start` and in the 5 s profile dump (`depois5s`), which
  on the silicon is the stall.
* `tools/wifi-oracle`: a minimal ESP-IDF 5.5.6 station (scan only, no
  credentials) that prints the same table at `boot`, `pos-init`,
  `pre-start`, `pos-start` and `pos-scan`.
* `scripts/regdiff.py A.log tagA B.log tagB`: every word that differs,
  with the bits set only on each side.

Format of a dump line: `REG <tag> <addr> <w0> <w1> <w2> <w3>`.

## Run (on the Mac with the Sticky)

```sh
# 1. the oracle (ESP-IDF 5.5.6 in the environment)
cd tools/wifi-oracle
idf.py set-target esp32s3 && idf.py build
idf.py -p /dev/cu.usbmodem... flash monitor | tee oracle.log   # until "ORACLE done"

# 2. our kernel, same windows
cd inferno-os/os/reterminal-sticky
make rootfs && make image INITMOD=/dis/sh.dis WIFI=3 WIFIPHY=1 WIFIPROF=1 WIFITRACE=1 WIFIINT=1
# mkflash + flash as usual; capture the console until "depois10s" -> inferno.log

# 3. diff
scripts/regdiff.py oracle.log pre-start inferno.log pre-start
scripts/regdiff.py oracle.log pos-start inferno.log depois5s
```

`idf.py flash` overwrites the bootloader and partition table, so flash the
Inferno image with the full `mkflash` output afterwards, as usual.

## Reading it

* `pre-start` vs `pre-start`: what IDF has done by the time it calls
  `esp_wifi_start` that we haven't. This is the interesting one: our
  `hal_init` runs inside `esp_wifi_start`.
* `pos-start` (oracle) vs `depois5s` (ours): what the MAC looks like with
  the handshake done, against ours stuck in it. Expect `0x60033d14` bit 0
  on the oracle side. The other differing bits in the same window hint at
  the FSM behind it.
* A difference in SYSTEM/SYSCON/RTC_CNTL at `pre-start` is a candidate
  register write for `wifi_power_domain_on()` or `_phy_enable`. Try it as a
  one-line change in the next silicon round.

## Result of the first diff (December 2026)

The DIG_PWC/DIG_ISO offsets were right; our extra bits there are only
FORCE_PU/FORCE_NOISO. The cause was SYSCON_WIFI_CLK_EN (0x60026014):
the IDF writes `SYSTEM_WIFI_CLK_EN = 0x00FB9FCF` at boot in
`esp_perip_clk_init()` and we never did (bits 6, 11, 12, 16 and 17
were missing). With it set, the 0x60033d14 handshake answers in one
poll, `hal_init` returns and `esp_wifi_start` gives 0. The next stop
is in the scan.

## Round 15: the MAC reset wiped the PHY calibration

With every blob-referenced register dumped (REGX lines) the pos-start diff
showed the FE block (0x60006000) half empty on our side: the TX gain and
pbus tables at 0x60006014..0x60006020 and 0x60006184..0x600061ac, which the
oracle fills during `register_chipv7_phy`, read 0.  The trace explains it:
the blob calls `_wifi_reset_mac` (slot 61) right after `_phy_enable`, and
our version pulsed WIFIBB_RST and FE_RST along with WIFIMAC_RST.  IDF's
`periph_module_reset(PERIPH_WIFI_MODULE)` on the S3 is WIFIMAC_RST alone.
Other differences still open: the oracle keeps the Bluetooth blocks in
reset (WIFI_RST_EN 0x3e08) and their clocks off (WIFI_CLK_EN ff87d850,
ours ffffffff), so the BT registers at 0x6001C000 read as bus noise there.
