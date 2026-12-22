# microSD card and buzzer

## microSD (`/dev/sd0data`)

`os/esp32s3/sd.c`, device `#H`, bound on `/dev` at boot.

| file | |
|---|---|
| `/dev/sd0data` | the card as a byte array; any offset, partial blocks are read-modify-write |
| `/dev/sd0ctl` | read: `type=SDHC blocks=… size=…MB init=… rd=… wr=… err=… back=… last=…` (`back`: errors a new init cured; `last`: the last failure); write `init` to re-probe |

SPI mode by bit-bang: SCK GPIO13, MOSI GPIO14, MISO GPIO12, CS GPIO8, power
SD_EN GPIO10 (already on: the panel needs it). SCK/MOSI are the e-ink panel's
bus; a refresh holds the bus lock (`spibuslock` in `epd.c`), so a card access
can wait for the end of a refresh. The card is probed on the first open, not
at boot. Without a card, opening `sd0data` fails with
`sem resposta ao CMD0 (sem cartao?)`.

### The card for apps

A card formatted for apps holds an Inferno kfs over the whole card
(`module/sdcard.m`, `appl/sticky/lib/sdcard.b`). Virgil → Apps → microSD
card formats one (`disk/kfs -r -b 8192 -A`: 8 KB blocks, so reaming a
32 GB card writes ~16 MB of free list instead of 128 MB), then restarts.
At boot `wm/wmstart` mounts it on `/n/sd` (`disk/kfs -A -c -n sd`) before
wm starts: wm and its clients fork the namespace, so that is the one place
a mount reaches every window, and a second kfs on the same card would
corrupt it. `-c` skips kfs's check at mount: the Sticky has no clean
shutdown, so the file system is never marked clean and the check would
walk the whole card on every boot; kfs does not buffer writes (`sync` is
a no-op), so a power cut can only leave an operation caught halfway.
Apps then install in `/n/sd/apps/<name>/` (`apps/README.md`).

Tested in QEMU with a memfs file bound over `/dev/sd0data`: format, mount,
an app installed on it and started from there (Chess, with its 955 KB
weights). Not yet on a real card.

File systems on the card, by hand:

```
# Inferno-native (formats the card: everything on it is lost)
mkdir /n/sd
mount -c {disk/kfs -r /dev/sd0data} /n/sd
# afterwards, without -r
mount -c {disk/kfs /dev/sd0data} /n/sd

# a FAT12/FAT16 card (dossrv has no FAT32)
dossrv -f /dev/sd0data -m /n/sd
```

Being a mounted directory, `/n/sd` can be exported over 9P like anything
else (see `docs/9p-serial.md`).

Tested in QEMU: the no-card path, and `disk/kfs` reaming and serving a file
in `/tmp` (create, write, read). The card protocol itself needs the hardware.

## Buzzer (`/dev/buzzer`)

The passive buzzer on GPIO48 is now driven by the LEDC (timer 0, channel 0,
40 MHz XTAL clock): a beep no longer holds the CPU, and it can last up to 10 s.

```
echo 440 300 > /dev/buzzer     # 440 Hz for 300 ms, returns at once
echo 0 > /dev/buzzer           # silence now
cat /dev/buzzer                # "440 300 ledc"
echo sw 440 300 > /dev/buzzer  # the old software tone, once
echo mode sw > /dev/buzzer     # software tone for every beep (fallback)
echo mode ledc > /dev/buzzer
```
