# Music

An MP3 player. The Sticky has no speaker, and its radio does Bluetooth LE
only, which carries no audio to headphones ([`docs/ble.md`](../../docs/ble.md)),
so the sound goes to an audio output somewhere else, chosen in the app:

| output | what it is |
|---|---|
| `computer` | `/n/client/dev/audio`: the emu on the computer, when the Sticky runs under `cpu` ([`docs/cpu.md`](../../docs/cpu.md)). inferno64sdl has `/dev/audio` on macOS (SDL3) and Linux (PulseAudio). |
| `<name>` | `/n/<name>/dev/audio`: any other Inferno machine mounted under `/n` |
| `this device` | `/dev/audio`, if a later board has one |

`Out:` cycles through the outputs found. Install it from **Virgil → Apps →
Get apps**; it does not ship in the image.

## Use

```
wm/music [folder]
```

The folder defaults to `/data/music`, else the first `/n/client/usr/*/music`
(under `cpu`, the emu's own tree: put the files in
`~/.sticky-wm/inferno64sdl/usr/<you>/music` on the Mac). Any folder can be
typed in the entry and opened; MP3 files one folder down (albums) are listed
too. Tap a track to play it; the next one follows. `<<` and `>>` move
through the list, `Play` toggles pause.

## How it works

| file | |
|---|---|
| `music.b` | the window (Tk) |
| `play.b`, `play.m` | the player: one process per track, steered by a channel |
| `inferno-os/appl/lib/mp3.b` | the decoder, `module/mp3.m` (generated from `appl/lib/mp3/mp3.b.in` by `gen.py`) |

The decoder is the Layer III path of [minimp3](https://github.com/lieff/minimp3)
(CC0) ported to fixed point, because the Sticky's kernel keeps the FPU off
and a Limbo `real` is a soft-float call there. Spectra and the IMDCT work at
2^22 per unit, the polyphase filter at 2^17, coefficients in Q14; the
multiplies are 32-bit split products the generator expands inline. Against
ffmpeg's float decoder it measures 65 to 75 dB SNR (44.1 kHz joint stereo,
48 kHz stereo, 22.05 kHz mono, full-scale noise without overflow). MPEG-1,
2 and 2.5 Layer III, CBR, VBR and free format; Layers I and II are not
decoded.

The audio device takes 8000, 11025, 22050 and 44100 Hz only: 48 and 32 kHz
are resampled to 44100, 24 and 16 kHz to 22050 (linear). Mono is written
as two equal channels.

## Speed

In QEMU with the deterministic clock (`ICOUNT=2`, about 250 MIPS), 4.07 s of
44.1 kHz stereo decode in 3.4 s (84% of real time) and in 2.6 s as mono
(64%). The synthesis filter is most of it. While a track plays the player
sets the CPU to 240 MHz (`/dev/power`, back to the previous speed when
it stops), and if decoding still takes over 85% of each frame's time for
two seconds it switches to mono (`Mono`, also a checkbox). Not yet
measured on the board, where PSRAM is slower than in QEMU and the PCM
(176 KB/s in stereo) crosses WiFi to the computer.
