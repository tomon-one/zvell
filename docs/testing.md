[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](testing.ru.md)

# Testing ZVELL

[Desktop, laptop and phone results](results.md)

## Run the suite

Run `make check` in the source directory. The tests generate their own inputs
and use temporary files. Python assertions must be enabled.

- [test.py](../test.py) compares decoded samples and stream parameters in 32 stereo
  round trips. It covers silence, noise, extreme values and delayed channels.
  It also checks tag edits, pictures, truncated input, bad checksums, overwrite
  protection and identical output across one to six requested threads.
  A separate test fills all 1,024 metadata slots, checks the cue sheet and
  padding, then decodes from 0, 10 and 20 seconds in the restored FLAC.
- [test_seek.c](../test_seek.c) checks the library with and without retained
  metadata. It seeks inside blocks, across boundaries and to the end of a track,
  then compares the remaining samples. It also checks an out-of-range seek.

## Check your own track

After the [README example](../README.md), run this in Bash with `metaflac`,
`flac` and `sha256sum` installed. It compares the sample rate, bit depth,
channel count and SHA-256 of the entire decoded PCM stream.

```bash
(
    set -eo pipefail
    signature() {
        metaflac --show-sample-rate --show-bps --show-channels "$1" || return 1
        flac -sdc --force-raw-format --endian=little --sign=signed "$1" | sha256sum
    }
    original=$(signature track.flac)
    restored=$(signature restored.flac)
    if [ "$original" != "$restored" ]; then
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

For a collection, sum each format's bytes before calculating the percentage
saved. For speed, time each command separately, alternate which runs first
and use the same thread count. Divide total audio duration by total elapsed
time. A result of 100× means one second of work per 100 seconds of audio.

## Measurements behind this beta

The encoder and decoder come from 0.7.0-dev.27. The measurements below used
that build and FLAC 1.5.0 at level 5. The beta archive contains the tests
and source code. The music collection is private.

On a Ryzen 5 5600, 179 full tracks (133 at 16 bits and 46 at 24 bits) took
5,476,508,467 bytes in ZVELL and 5,646,684,859 bytes in the FLAC baseline
recorded earlier on the same collection. The difference was 3.01%.

For encoding speed we used 36 clips of 30 seconds each, including 13 at
24 bits. Both programs read FLAC. The timings include process startup and output.
Each pair shows one thread followed by two.

| Device | ZVELL | FLAC level 5 |
|---|---:|---:|
| Ryzen 5 5600, Linux | 411× / 792× | 354× / 671× |
| TECNO LF7n, Android | 108× / 188× | 123× / 208× |

The PC build used GCC with `-O3 -march=native`. The phone build used Clang
with `-O3 -march=armv8-a+crc`. The default Makefile targets a broader range of CPUs.
We checked the beta archive separately on all 36 clips on both devices.
All PCM hashes matched, including four files exchanged in each direction.
