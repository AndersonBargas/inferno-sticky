# Microphone

The Sticky has a PDM MEMS microphone: clock on GPIO19, data on GPIO20,
power on GPIO38 (active high). The kernel reads it through I2S0 in PDM
mode with the hardware PDM-to-PCM filter, so what comes out is plain PCM:
**16 kHz, 16-bit little-endian, mono**.

## Files

| file | what it does |
|---|---|
| `/dev/mic` | read: PCM samples. Opening it powers the microphone, closing it turns it off. One reader at a time (`device or object already in use`). |
| `/dev/micctl` | read: `rate 16000 bits 16 chans 1 gain 16 slot left on 0 bytes ... drops ... overruns ... stalls ... polls ... raw MIN MAX`; write: `gain N` (1..64, a software multiplier; 16 by default) or `slot left\|right\|both` (the PDM slot, from the next open; `both` gives interleaved stereo). |

`raw MIN MAX` is the PCM range of the last buffer before the DC blocker:
a range that does not move with sound means the slot or the pins are
wrong. Opening and closing print a line on the console (`mic: on, slot
left, gain 16` / `mic: off, N bytes, drops ... stalls ..., last raw
MIN..MAX`).

A read waits at most 1 s for data. Without a microphone (or in QEMU,
which does not model I2S or GDMA) it fails with `mic: no data from the
microphone` instead of hanging.

## The `mic` command

```
mic -l              # level for 3 s: one line per second, rms and peak (0..32767) and a bar
mic -l -s 10 -g 4   # 10 s, gain 4
mic -s 5 > /tmp/a.raw        # 5 s of raw PCM
mic -w -s 5 > /tmp/a.wav     # the same with a WAV header
```

On a host, the raw file plays with `play -t raw -r 16000 -e signed -b 16 -c 1 a.raw` (sox).

## How it works (`inferno-os/os/esp32s3/pdm.c`)

- I2S0 RX as master, PDM in, PDM2PCM on, 64x decimation: the PDM clock is
  16000 × 64 = 1.024 MHz, from PLL_F160M through MCLK = 160 MHz / (19 + 17/32)
  = 8.192 MHz and BCLK = MCLK / 8. The register sequence follows IDF v5.5
  (`i2s_pdm.c`, `i2s_ll.h`).
- The S3's I2S has no FIFO register the CPU can read, so the samples come
  through GDMA RX channel 0: a circular list of 8 descriptors of 512 bytes
  (16 ms each, 128 ms in total) in internal DRAM, because GDMA cannot reach
  the PSRAM pool without cache maintenance. The DMA buffers cost 4 KB of `.bss`.
- The first 128 ms after a start are dropped: the PDM2PCM filter settles
  with peaks of ~13000. Measured on the Sticky (mic-r2, gain 1): the raw
  PCM sits around +1400, the level after the DC blocker is rms ~27 in a
  quiet room and ~60 with speech from a laptop speaker nearby, hence the
  default gain of 16. The RIGHT slot reads a constant -30935 (nothing is
  wired there).
- No interrupt line: a kproc polls the channel every tick (10 ms),
  takes every buffer the DMA closed since its last look (`IN_SUC_EOF_DES_ADDR`),
  removes the DC offset (the S3's PDM filter has no high-pass), applies the
  gain and queues the samples (up to 32 KB, ~1 s) for the reader. A full
  queue drops new blocks and counts them in `drops`; a kproc that finds the
  whole ring closed counts an `overrun`. 250 ms without a closed buffer
  counts a `stall`, prints the GDMA state on the console (the first five
  times) and restarts the receiver and the DMA.
- The slot mask has bit 0 = RIGHT (SELECT pulled up) and bit 1 = LEFT
  (SELECT pulled down), as `I2S_PDM_SLOT_RIGHT/LEFT` in IDF's
  `hal/i2s_types.h`. The Sticky's microphone is on the LEFT slot (IDF's
  mono default); the first version enabled bit 0 and read silence.
- GPIO19/20 are also the USB D-/D+ pads of the S3; opening the microphone
  takes them from the USB PHY. The Sticky's USB-C port is UART0 behind a
  CH343P bridge, so the console is not affected.

A board gets the driver by defining `BOARD_MIC_CLK`, `BOARD_MIC_DATA` and
`BOARD_MIC_EN` in its `board.h` and listing `pdm.o` in its `BOARDOBJ`.
