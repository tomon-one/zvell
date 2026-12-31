[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](testing.ru.md)

# Testing ZVELL

[ZVELL 0.2.0 benchmarks and earlier results](results.md)

## Run the suite

Run `make check` in the source directory. The tests generate their own inputs
and use temporary files. Python assertions must be enabled.

- The C API and WAV tests cover 372 combinations of 1–12 channels and
  29 integer depths plus Float32 and Float64. The float checks compare the
  actual bits of signed zeros, subnormals, infinities and NaNs. The WAV tests
  distinguish 7.1 from 5.1.2 and include 7.1.4, malformed chunks and size limits.
  The suite also reads files from v6 and v7 and checks upgrades to v2 on tag edits.
- RIFF and RF64 tests compare whole files, including 16-, 18- and 40-byte
  `fmt ` payloads, sample storage width, padding and chunks after the audio.
  They also cover legacy export, tag edits, a second trip through FLAC,
  a chunk header split across two metadata blocks and invalid `ds64` fields.
  The suite edits tags on a WAV with a 64 MiB JUNK chunk and checks every
  byte after export.
- FLAC tests include 65 MiB across five application blocks, a long trailer
  split across `zvF1` blocks and a picture read by offset in the C API.
  They also cover split and full-size comments, user applications with the same
  IDs as restoration data and a failed conversion racing a successful retry.
- The C API and the CLI cover all 232 [FLAC combinations](https://www.rfc-editor.org/rfc/rfc9639.html#section-8.2)
  of 1–8 channels and 4–32 bits. The C test generates inputs with libFLAC at
  1, 44,100 and 1,048,575 Hz across the set. The CLI test compares PCM from
  the input, ZVELL and restored FLAC, including channel order. It also checks
  speaker masks, metadata and identical output from one and three threads.
  With `--exact` it compares every byte of the restored FLAC in all 232 cases.
  Additional cases cover different frame sizes, unknown duration, tag changes,
  trailing bytes and corrupt frame records with a valid outer checksum.
  V7 cases include swapped packets, inconsistent lengths and invalid low bits.
- [test.py](../test.py) compares decoded samples and stream parameters in 32 mono
  and 32 stereo round trips. It covers silence, noise, extreme values and delayed
  channels. It decodes the hand-packed [format examples](format.md).
  It also checks tag edits, pictures, truncated input, bad checksums, overwrite
  protection and identical output across one to six requested threads.
  A separate test fills all 1,024 metadata slots, checks the cue sheet and
  padding, then decodes from 0, 10 and 20 seconds in the restored FLAC.
- [test_seek.c](../test_seek.c) checks all 3,968 packet lengths for mono and
  stereo at 16 and 24 bits. With and without retained metadata, it seeks
  inside blocks, across boundaries and to the end of a track,
  then compares the remaining samples. It also checks an out-of-range seek.

## Test the 4 GiB boundary

Run `ZVELL_TEST_LARGE=1 make check` to include the large-file tests. Set
`TMPDIR` to a directory with 36 GiB free, or 21 GiB if it supports sparse files.
The test compares a whole RIFF file just below 4 GiB with the restored copy.
It then simulates a legacy ZVELL file with no saved `fmt `. The larger header
and trailing iXML chunk require RF64. The test checks the 64-bit sizes,
all samples and the trailing chunk, then encodes the RF64 file again.
The second test first checks that the converter rejects RF64 input requiring
more than 1,024 metadata blocks without leaving a partial file.
It then writes five 2 GiB JUNK chunks after three samples in RF64.
It checks the extended length in the v2 header and compares the entire
restored file. This synthetic case tests file offsets beyond 32 bits.

## Check your own track

After the [README example](../README.md), run this in Bash with Python 3, `metaflac`
and `sha256sum` installed. It compares the sample rate, bit depth, channel count
and SHA-256 of the decoded PCM. Run all three decodes on the same machine.

```bash
(
    set -eo pipefail
    make bench
    input=$(metaflac --show-sample-rate --show-bps --show-channels track.flac)
    intermediate=$(python3 -c '
import struct
with open("track.zvell", "rb") as f:
    bits, channels, flags, rate = struct.unpack("<5xBBBI", f.read(12))
if flags & 2:
    raise SystemExit("Expected integer PCM")
print(rate, bits, channels, sep="\n")')
    output=$(metaflac --show-sample-rate --show-bps --show-channels restored.flac)
    original=$(./bench --pcm track.flac | sha256sum)
    packed=$(./bench --pcm track.zvell | sha256sum)
    restored=$(./bench --pcm restored.flac | sha256sum)
    if [[ "$input" != "$intermediate" || "$input" != "$output" ||
          "$original" != "$packed" || "$original" != "$restored" ]]; then
        echo "Audio mismatch" >&2
        exit 1
    fi
    echo "PCM and stream parameters match"
)
```

Look for `PCM and stream parameters match`. This check ignores tags and artwork.
To inspect tags, run `./zvell tags track.zvell`.

## Compare file sizes

Start from the same FLAC file for both encoders. Use new output paths.

```sh
./zvell encode -j1 track.flac test.zvell
flac -5 -j1 --no-padding --no-seektable -o reference.flac track.flac
wc -c test.zvell reference.flac
```

The percentage printed by `zvell encode` uses the size of `track.flac` as its
baseline. Padding in that file can make the savings look larger. Compare the
two individual byte counts above. On short or noisy tracks, the ZVELL file
can be larger than the freshly encoded FLAC.

For a collection, add up the output file sizes for each format. The percentage
saved is `100 × (1 − Z / F)`, where `Z` and `F` are the totals in bytes for
ZVELL and FLAC on the same inputs. Use the default mode for this comparison.
`--exact` stores extra data to reconstruct the original FLAC byte for byte.

For speed, time each command separately, alternate which runs first
and use the same thread count. Divide total audio duration by total elapsed
time. A result of 100× means one second of work per 100 seconds of audio.

## Measurements behind this beta

These measurements date back to **0.1.0-beta.1**. We compared the internal
build `0.7.0-dev.27` with FLAC 1.5.0 at level 5 on two sets of stereo recordings.
The [public beta](results.md) used the same codec and was timed separately.
The source archive includes the tests. The music collection is private.

On a Ryzen 5 5600, 179 full tracks (133 at 16 bits and 46 at 24 bits) took
5,476,508,467 bytes in ZVELL and 5,646,684,859 bytes in the FLAC baseline
recorded earlier on the same collection. The difference was 3.01%.

For encoding speed we used 36 clips of 30 seconds each, including 13 at
24 bits. On the same Ryzen, the same build saved 2.91% on these clips
compared with 3.01% on the full tracks.
Both programs read FLAC. The timings include process startup and output.
Each pair shows one thread followed by two.

| Device | ZVELL | FLAC level 5 |
|---|---:|---:|
| Ryzen 5 5600, Linux | 411× / 792× | 354× / 671× |
| TECNO LF7n, Android | 108× / 188× | 123× / 208× |

The PC build used GCC with `-O3 -march=native`. The phone build used Clang
with `-O3 -march=armv8-a+crc`. The default Makefile targets a broader range of CPUs.
We checked the beta archive separately on all 36 clips on both devices.
All PCM hashes matched, including four files exchanged in each direction.
