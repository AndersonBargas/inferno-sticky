# microSD card and buzzer

## microSD (`/dev/sd0data`)

`os/esp32s3/sd.c`, device `#H`, bound on `/dev` at boot.

| file | |
|---|---|
| `/dev/sd0data` | the card as a byte array; any offset, partial blocks are read-modify-write |
| `/dev/sd0ctl` | read: `type=SDHC blocks=… size=…MB init=… rd=… wr=… err=…`; write `init` to re-probe |

SPI mode by bit-bang: SCK GPIO13, MOSI GPIO14, MISO GPIO12, CS GPIO8, power
SD_EN GPIO10 (already on: the panel needs it). SCK/MOSI are the e-ink panel's
bus; a refresh holds the bus lock (`spibuslock` in `epd.c`), so a card access
can wait for the end of a refresh. The card is probed on the first open, not
at boot. Without a card, opening `sd0data` fails with
`sem resposta ao CMD0 (sem cartao?)`.

File systems on the card:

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
