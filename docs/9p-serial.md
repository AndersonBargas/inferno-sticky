# 9P over the USB-C cable

The Sticky's USB-C port is UART0 (GPIO43/44) behind a CH343P USB-UART bridge:
the same cable that carries the console can carry a 9P session. Until WiFi and
an IP stack exist this is the Sticky's network: the host sees the Sticky's
namespace (sensors included) as files, and the Sticky can mount file servers
from the host.

## Kernel pieces

| piece | what it does |
|---|---|
| `#M` (`os/port/devmnt.c`) | the 9P client: `mount(2)` of any server |
| `exportfs` (`os/port/exportfs.c`) | the 9P server behind `sys->export` (`export(1)`) |
| `#t` (`os/esp32s3/devuart.c`) | `/dev/eia0`, `/dev/eia0ctl`, `/dev/eia0status` |
| `os/esp32s3/uart.c` | RX interrupt (FIFO half full or ~1 character of silence) and raw mode |

Opening `/dev/eia0` puts UART0 in **raw mode**: input stops reaching the shell
and the kernel's console output stops going out on the wire (it still goes to
`/dev/log` and the screen). Closing it gives the line back to the console.
Only one process can hold `/dev/eia0` at a time.

`/dev/eia0status` (and reading `/dev/eia0ctl`):

```
b115200 raw=0 intr=1 rx=20 drop=0 ovf=0 irq=1 keys=20/0
```

`intr=1` means the RX interrupt is installed; `drop` counts bytes lost because
a queue was full, `ovf` hardware FIFO overflows. `keys` is how many keys were
typed on the console and how many of them were dropped because no program had
read the 1000 or so before them. `echo b921600 >
/dev/eia0ctl` changes the baud rate (the host side must change too).

User programs in the root FS: `mount`, `export`, `bind`, `unmount`, `ns`, and
`/dis/lib/dial.dis` (which `mount` loads).

## Sticky serves, host mounts

On the Sticky, from the serial console or the on-glass one (the serial console
goes quiet as soon as `export` opens the line, which is expected):

```
export / /dev/eia0 &
```

On the host, close any serial monitor and bridge the tty to a TCP port:

```sh
# macOS (the device name changes per unit)
socat TCP-LISTEN:5640,reuseaddr /dev/cu.usbmodemXXXX,raw,echo=0,b115200
# Linux
socat TCP-LISTEN:5640,reuseaddr /dev/ttyACM0,raw,echo=0,b115200
```

Then any 9P client works, for instance plan9port:

```sh
9p -a 'tcp!localhost!5640' ls dev
9p -a 'tcp!localhost!5640' read dev/th
```

or the Linux kernel client:

```sh
sudo mount -t 9p -o trans=tcp,port=5640,version=9p2000 127.0.0.1 /mnt/sticky
```

## Host serves, Sticky mounts

With a 9P server listening on the host (plan9port, a hosted Inferno `emu`,
`u9fs`, ...) bridged to the tty the other way round:

```sh
socat /dev/cu.usbmodemXXXX,raw,echo=0,b115200 TCP:localhost:5640
```

On the Sticky:

```
mkdir /tmp/h
mount -A /dev/eia0 /tmp/h
```

`-A` skips Inferno authentication (the Keyring module is not in this kernel
yet). `unmount /tmp/h` closes the line and the serial console comes back.

## Tested

In the Espressif QEMU (`esp_develop_9.2.2_20250817`) with UART0 on a TCP
socket, driven by a small Python 9P client/server:

- `export / /dev/eia0`: version, attach, walk `dev/sysname`, read the `/dis`
  directory, and read `/dis/sh.dis` (41,262 bytes) byte-identical to the file
  in `rootimg/`.
- `mount -A /dev/eia0 /tmp/h; cat /tmp/h/hello; ls -l /tmp/h; unmount /tmp/h`:
  the Sticky sent version, attach, walk, open, read, clunk, stat; the file
  content and the directory listing were right, and the console came back
  after `unmount`.

QEMU does not model the line speed, so throughput on hardware is bounded by
the baud rate: ~11 KB/s at 115200, ~90 KB/s at 921600.

## Limits

- A kernel panic while the line is in raw mode is not printed on the serial
  (it is in `/dev/log` and on the screen).
- Inferno authentication (`mount` without `-A`) needs the Keyring module,
  which is not linked yet.
