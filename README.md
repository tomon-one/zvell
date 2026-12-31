<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/zvell-wordmark-ivory.svg">
    <img alt="ZVELL" src="assets/zvell-wordmark-ink.svg" width="360">
  </picture>
</h1>

🇬🇧 English · [🇷🇺 Русский](README.ru.md)

ZVELL is a lossless audio codec for 1–12 channels. It supports signed 4–32-bit
PCM and IEEE Float32 and Float64. The command-line tool converts FLAC or WAV
to `.zvell` and back. The C library lets a player
decode tracks, read tags and seek to an exact sample frame.

ZVELL 0.2.0 reads [ZVLG v2](docs/format.md) and v6. Encoding a track
or editing its tags produces a v2 file. If your player uses the decoder
from 0.1.0-beta.1, [update it](docs/integration.md) before converting your
library. The old decoder only reads v6 stereo files.

## Try it on one track

On Linux, build with GNU Make and GCC with OpenMP support. The converter needs
libFLAC 1.5.0 and libmd, including the development headers. For the tests,
install Python 3.9 or later and the `flac` command.

```sh
make
make check
./zvell --version
```

Run these commands from the same directory with a FLAC file named
`track.flac`. Choose new names for both outputs. ZVELL refuses to overwrite files.

```sh
./zvell encode track.flac track.zvell
./zvell decode track.zvell restored.flac
flac -t restored.flac
```

The last command checks the restored FLAC for errors. To compare every audio
sample against the original, follow the [PCM check](docs/testing.md).
If you need the original FLAC file byte for byte, use
[`./zvell encode --exact track.flac archive.zvell`](docs/cli.md#byte-exact-flac).
The same `decode` command restores it. WAV and RF64 do this by default.
For floating-point audio and tracks with more than eight channels, use
[WAV input and output](docs/cli.md#wav-files).

## How it works

The encoder splits a track into blocks of up to 3,968 samples per channel.
It predicts samples from their history and can use similarities between adjacent
channels. It splits wide samples into groups of up to 24 bits. For floating-point
audio it preserves the entire bit pattern, including signed zeros and NaN payloads.
It stores the prediction error so the decoder can recover each sample exactly.
A checksum lets the decoder detect damage to a block.

## What to expect

On 189 full stereo tracks, ZVELL 0.2.0 used **3.04% less space** than FLAC
level 5, saving 179 MB. Each track was exactly the same size as
in 0.1.0-beta.1. On 36 short clips the savings were 2.91%.
[See the inputs, file sizes and timings](docs/results.md).

## Known limitations

- FLAC supports 1–8 channels of integer PCM. WAV supports the full ZVELL
  range. Large WAV files use RF64 automatically. Changing the speaker layout
  or forcing RIFF to RF64 changes the output header.
- Default FLAC conversion preserves samples, tags, pictures, cue sheets and
  application blocks. It rebuilds the FLAC frames, seek table and padding.
  `--exact` takes an extra pass and stores the original encoding choices.
  File identity requires an unedited round trip with a compatible converter.
- Metadata and restoration data share up to 1,024 blocks of just under 16 MiB
  each. Older builds cannot open files with more than 64 MiB of metadata.
  The decoder checks all metadata before playing the first sample.
- The player needs a ZVELL decoder. If yours lacks one, export FLAC or WAV.
  Earlier ZVLL files require their original decoder.
- Different CPUs can produce different compressed bytes for the same audio.
  The decoded samples must still match.

## Guides and source

- [Changes since the first beta](CHANGELOG.md)
- [Convert files, set the thread count and edit tags](docs/cli.md)
- [Add playback to a C application](docs/integration.md) · [API header](zvell.h)
- [ZVLG v2 binary format, older files and decoder examples](docs/format.md)
- [Run the tests and compare codecs](docs/testing.md) · [CLI tests](test.py) · [Library tests](test_seek.c)
- [Desktop, laptop and phone results](docs/results.md) · [bench.c](bench.c)

Tomon used OpenAI Codex to develop the codec and write the tests and documentation.

[Apache License 2.0](LICENSE)

<sub>Built long before daylight</sub>
