# Sampler sample format

Sampler banks live in `SAMPLER/` on a USB stick: four banks, each with up to eight one-shot
samples, one per pad, in WAV or Ogg Vorbis.

| Side | Component | Source |
|---|---|---|
| Reader | `azstem.so` | `src/azstem/sampler.c` (bank discovery, file names, playback); decoding and the stick search are Drum Roll's (`src/azstem/drumroll.c`, see [DRUM-ROLLS-FORMAT.md](DRUM-ROLLS-FORMAT.md)) |
| Controls | `azmod.so` | `src/azmod/sampler_pads.c`, `src/azmod/sampler_pads.h`, `src/azmod/bus_interpose.c` |
| Writer | AZ-MODS desktop app | copies a user's sample into a pad slot |

## Controls

The Sampler is switched on in the Mod Menu. It takes over the **KEY SHIFT** pad page
(SHIFT + SLIP LOOP, or SLIP LOOP pressed again in SLIP LOOP). With it off, KEY SHIFT is the
deck's own.

| Control | Action |
|---|---|
| Pad N (KEY SHIFT page) | plays the bank's `padN` once from the start. Pressing it again restarts it; the cut hit fades out over 192 frames. Different pads play together |
| The pad presses | never reach the deck software on that page, so the key never changes |
| Mod Menu > Sampler > Bank | which bank plays, on every deck |

A key shift set before the Sampler was turned on stays on the track; to change it, turn the
Sampler off and use the KEY SHIFT pads. A pad still held when the page changes does nothing on
the new page until it is let go and pressed again.

Each deck (1 to 4) has its own eight voices: a pad pressed on deck 2 plays on deck 2's
channel. The sample is mixed on top of the deck's audio, after the deck's own processing,
so it plays on a deck that is playing, paused or empty. Key shift, tempo and the beat grid
do not apply to it.

The pad LEDs: a pad with a sample shows its color dimmed, a sounding pad its color at full,
a pad with no sample stays dark. The pad tiles on the screen read SAMPLE 1 to SAMPLE 8 and
follow the LEDs: each tile is filled with the color its pad LED shows (dim while loaded, full
while sounding), and a pad with no sample shows an unlit tile with a dimmed label. The
caption reads SAMPLER.

## Layout

```
<stick>/
  SAMPLER/
    Bank 1/
      pad1.wav
      pad2.wav
      ...
      pad8.ogg
    Bank 2/
    Bank 3/
    Bank 4/
```

| Rule | Detail |
|---|---|
| `SAMPLER` | a directory, name matched ignoring ASCII case. Found on any mounted USB, as `DRUM ROLLS/` is ([DRUM-ROLLS-FORMAT.md, "Which USB"](DRUM-ROLLS-FORMAT.md#which-usb)) |
| `Bank 1` to `Bank 4` | directories directly inside it, matched ignoring ASCII case, one space, no leading zero |
| `pad1` to `pad8` | a file is a pad only when its whole name, before the extension, is `pad` and one digit 1 to 8, ignoring ASCII case: `pad1.wav`, `PAD3.WAV`, `Pad8.ogg`. `pad10.wav`, `pad01.wav`, `xpad1.wav`, `pad1 copy.wav` and `pad1.wav.part` are not pads |
| Extension | `.wav` or `.ogg`, ignoring case. A pad with both: the `.wav` |
| Dot names | entries whose name starts with `.` are skipped, so macOS `._pad1.wav` files are never a sample |
| Anything else | ignored |

## When samples load

A bank loads when the Sampler is turned on, when another bank is selected, and when
`SAMPLER/` is found while the Sampler is on (a USB put in later, or replacing the one the
bank came from). Turning the Sampler off frees the samples. While it is off nothing is
decoded and no file on the USB is held open.

A selected bank that is missing, or holds no usable file, loads empty: every pad is dark and
plays nothing. Removing the USB keeps the loaded bank playing from memory.

When no `SAMPLER/Bank N` folder is found, the Sampler row reads "Sampler - no samples on
USB".

The Mod Menu's Bank row grays a bank that is not on the USB: its folder is missing, or it
holds no `pad1` to `pad8` `.wav` / `.ogg` file. A grayed bank cannot be selected. When the
selected bank goes missing (another USB put in), it stays selected and is shown grayed; its
pads are empty until a USB with that bank is back or another bank is picked. The list is
taken when `SAMPLER/` is found and again each time a bank loads, so a bank added while the USB
stays in shows after the Sampler is turned off and on, or another bank is picked.

## Audio

Decoding is Drum Roll's: the accepted WAV formats, the resampling to 44100 Hz, the channel
handling and the Ogg Vorbis decoder are those in
[DRUM-ROLLS-FORMAT.md, "Audio encoding"](DRUM-ROLLS-FORMAT.md#audio-encoding). Each sample is
capped at **8 seconds** (the rest of a longer file is not read). A full bank at the cap is
about 23 MB of memory (8 pads x 8 s x 352,800 bytes per second). A file that does not decode
leaves its pad empty.

Each hit starts at the first sample with a 16-frame fade-in, and the last 192 frames fade out.
Every sample is leveled as its bank loads, so all play at about the same loudness at 100 % volume:
its loudest 400 ms at -18 dBFS RMS, turned up by 12 dB at most and never past a peak of -0.5 dBFS.
The volume slider (0 to 200 %) stops at the same peak. A silent file is left as it is. The files are
not changed.

## Writing a bank

Write each file under a dot name (`.pad1.wav.part`), then rename it to `padN.<ext>`, and
remove the macOS `._` files, as for a drum roll bank
([DRUM-ROLLS-FORMAT.md, "Writing a bank safely"](DRUM-ROLLS-FORMAT.md#writing-a-bank-safely)).
Before writing a pad, remove any other file in the bank for the same pad (`padN.wav` and
`padN.ogg`). A bank changed while it is loaded is heard after the Sampler is turned off and on,
or after switching banks.
