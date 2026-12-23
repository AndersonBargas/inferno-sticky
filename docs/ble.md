# Bluetooth LE

The ESP32-S3 radio does Bluetooth LE 5.0 only. It has no Bluetooth
Classic, so there is no A2DP: ordinary Bluetooth headphones and speakers
cannot play from the Sticky. LE Audio (LC3, isochronous channels) is not
available on the S3 either; Espressif ships it only for newer chips.
To hear MP3s, the Music app ([`apps/music`](../apps/music/README.md))
plays them through the computer's speakers over `cpu`.

What the port has is the LE controller and a host in Limbo:

    kernel  #b/hci, #b/hcictl     Espressif's controller blob, plain HCI
    Limbo   blefs  -> /n/ble      GAP scan/connect, L2CAP, ATT/GATT client

## In Virgil

Virgil's **Bluetooth** page (`appl/sticky/settings/virgil.b`) is the
front of all this. *Turn on* starts `blefs` on `/dev/hci` (or on
`/chan/hcisim`, when the image has no controller and a `blesim` runs);
*Devices in range* scans for four seconds and lists what answered; a tap
on a device connects and shows its services, with the device name and
the battery level when it has them. *Turn off* unmounts `/n/ble`: blefs
resets the controller (links and scan go away) and exits. The controller
itself stays up until the next restart. The setting is not kept: after a
restart Bluetooth is off again.

## Building

The release images are built with `BLE=1`.

    make image ... WIFI=3 WIFIPHY=1 BLE=1

`BLE=1` needs `WIFI=3`: the controller shares the WiFi shim (semaphores,
queues, tasks, the window-saving block of `wifi/osi_block.c`) and the PHY
bring-up. The first build extracts `libbtdm_app.a` and `libbtbb.a` from
the IDF tree into `os/esp32s3/ble/obj/` (`ble/extract.py`, like the WiFi
blobs). The controller costs about 4 KB of static DRAM; the rest it allocates when it is turned on.

Generated files, rebuilt with `make ble-gen` after an IDF update:

| file | from | what |
|------|------|------|
| `ble/btosi.h`, `btosi_vtable.c`, `btosi_stubs.S` | `gen.py` | the 63-slot `struct osi_funcs_t` (v0x0001000B) and one windowed->call0 trampoline per slot |
| `ble/btcfg.c` | `gencfg.py` | `BT_CONTROLLER_INIT_CONFIG_DEFAULT()` for `sdkconfig-ble.h`, compiled with the IDF headers |
| `ble/romble.ld` | `genrom.py` | the ROM addresses of the LE features we turn on (the WiFi `rom.ld` pins them to 0) |

## The kernel device

`#b` is bound after `/dev` at boot.

* `/dev/hcictl`: the controller is off at boot. `echo on > /dev/hcictl`
  brings it up (needs `WIFIPHY=1`, the real PHY). Reading gives the state,
  the controller version, the public address, packet counters and how
  much internal RAM the controller took. `off` is refused: the blob has no
  clean shutdown without a reboot.
* `/dev/hci`: H4 packets, one per read or write. Writes take a command
  (`0x01`) or ACL data (`0x02`); reads give events (`0x04`) or ACL data.
  One opener at a time.

## blefs

    blefs [-D] [-d /dev/hci] [-m /n/ble]

Opens the HCI file (writing `on` to its `ctl` first), resets the
controller and serves:

    /n/ble/ctl            scan on | scan off
                          connect <addr> [public|random]
                          disconnect <addr>
                          read: local address, scan state, connections
    /n/ble/devices        what the scan saw: addr type rssi name
    /n/ble/<addr>/ctl     the connection: handle, MTU, discovery state
    /n/ble/<addr>/<service>/<characteristic>/
                  value   read: the value (long reads included); write: write it
                  notify  each read blocks for the next notification
                  props   properties and handles

UUIDs are 16-bit (`180f`) or the full 128-bit form. After `connect`, blefs
exchanges the MTU (up to 247) and discovers every service,
characteristic and CCCD; the connection's `ctl` says `ready` when the
tree is complete. Opening `notify` writes the CCCD, the last close clears
it. Values are raw bytes: `cat value | xd` to look at binary ones.

Example, a heart-rate or battery sensor:

    echo scan on > /n/ble/ctl
    cat /n/ble/devices
    echo scan off > /n/ble/ctl
    echo connect c4:7f:51:12:34:56 random > /n/ble/ctl
    cat /n/ble/c4:7f:51:12:34:56/180f/2a19/value | xd
    cat /n/ble/c4:7f:51:12:34:56/180d/2a37/notify

Not done yet: pairing and encryption (SMP answers "pairing not
supported"), the peripheral role (advertising our own GATT server), and
connection parameter updates requested by the peer (rejected).

## Testing without a radio

`blesim` is a fake controller on a `file2chan`: it advertises a
"Sim-Sensor" while scanning, accepts a connection, and serves a GATT
database with the device name, a battery level that notifies once a
second, and a 128-bit read/write characteristic.

    blesim &
    blefs -d /chan/hcisim &

This runs on any image, QEMU included. It is how blefs was tested:
scan, connect, discovery, read, write, notify and disconnect.

## Known limits of the controller shim

* No software coexistence with WiFi: IDF's `libcoexist` is not linked, so
  WiFi and BLE share the antenna by the hardware arbiter only. Expect
  BLE to lose packets while WiFi is busy.
* No modem sleep: the low-power clock is the main crystal / 40, and the
  controller keeps the radio domain powered while on.
* The controller interrupts run at level 1 (the kernel's only level);
  IDF uses level 3. This is the first thing to look at if the
  controller asserts on the board.
* The controller needs about 27 KB of internal (DMA) RAM when it is
  turned on: the baseband writes what it receives into the exchange
  memory by DMA, and PSRAM is not on that bus. `hcictl` shows how much it
  got (`sram`) and how much fell back to PSRAM (`pmem`). `pmem` must be
  0: on the board, with 15 KB in PSRAM, the scan ran and every
  advertising report arrived with the address 00:00:00:00:00:00. A
  `BLE=1` kernel therefore keeps 34 KB of bank 0 away from the kernel
  stacks (`KSTACKDRAMRES`, `mem.h`): one stack lives in DRAM instead of
  three. blefs drops zero-address reports and Virgil says "Radio memory
  is short" when `pmem` is not 0.
