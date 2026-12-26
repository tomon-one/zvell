<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/zvell-wordmark-ivory.svg">
    <img alt="ZVELL" src="assets/zvell-wordmark-ink.svg" width="360">
  </picture>
</h1>

🇬🇧 English · [🇷🇺 Русский](README.ru.md)

ZVELL is a lossless audio codec for 16-bit and 24-bit stereo. The command-line
tool converts FLAC files to `.zvell` and back. The C library lets a player
decode tracks, read tags and seek to an exact sample frame.

The tool version is **0.1.0-beta.1**. The first four bytes of a file spell
`ZVLG`. The next byte identifies the format version, currently 6.
Keep the original FLAC files while testing. Future releases may change the format.

## Try it on one track

On Linux, build with GNU Make and GCC with OpenMP support. The converter needs
libFLAC 1.5.0 and libmd, including the development headers. For the tests,
install Python 3.9 or later and the `flac` command.

```sh
make
make check
./zvell --version
```

Run these commands from the same directory with a stereo file named
`track.flac`. Choose new names for both outputs. ZVELL refuses to overwrite files.

```sh
./zvell encode track.flac track.zvell
./zvell decode track.zvell restored.flac
flac -t restored.flac
```

The last command checks the restored FLAC for errors. To compare every audio
sample against the original, follow the [PCM check](docs/testing.md).

## How it works

The encoder splits a track into blocks of up to 3,968 stereo frames. It can
use the similarities between the left and right channels to predict samples.
It stores the prediction error so the decoder can recover each sample exactly.
A checksum lets the decoder detect damage to a block.

## What to expect

On a collection of 179 tracks, ZVELL saved 170 MB (3.01%) compared with
FLAC level 5. Encoding the same set of 36 clips was faster than FLAC on a
Ryzen 5 5600 and slower on an Android phone. [See the measurements](docs/testing.md)
for the builds, inputs and timings.

## Known limitations

- The converter accepts stereo FLAC only. Mono, surround and floating-point
  audio are outside the scope of this beta.
- Decoding restores the original samples, rate and bit depth. The FLAC file
  itself can differ. The converter preserves tags, pictures, cue sheets and
  application blocks (up to 1,024 blocks and 64 MiB total). It builds a new
  seek table and reserves 8 KiB for tag edits in the restored FLAC.
- The player needs a ZVELL decoder. If yours lacks one, convert back to FLAC.
  This release reads ZVLG v6 only. Earlier ZVLL files require their original decoder.
- Different CPUs can produce different compressed bytes for the same audio.
  The decoded samples must still match.

## Guides and source

- [Convert files, set the thread count and edit tags](docs/cli.md)
- [Add playback to a C application](docs/integration.md) · [API header](zvell.h)
- [Run the tests and compare codecs](docs/testing.md) · [CLI tests](test.py) · [Library tests](test_seek.c)
- [Desktop, laptop and phone results](docs/results.md) · [bench.c](bench.c)

[Apache License 2.0](LICENSE)

<sub>Built long before daylight</sub>
