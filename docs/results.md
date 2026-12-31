[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](results.ru.md)

# Test results

## 0.2.0

### File size

We encoded the same 189 full stereo tracks with ZVELL 0.2.0, 0.1.0-beta.1
and FLAC 1.5.0. Both ZVELL versions produced the same size for each track.
The file headers differ because 0.2.0 writes ZVLG v2 and the beta wrote v6.

| Input | FLAC -5, bytes | ZVELL 0.2.0, bytes | Space saved |
|---|---:|---:|---:|
| 143 full tracks, 16-bit | 3,607,258,482 | 3,480,545,111 | 3.51% |
| 46 full tracks, 24-bit | 2,281,230,278 | 2,229,148,090 | 2.28% |
| **All 189 tracks** | **5,888,488,760** | **5,709,693,201** | **3.04%** |
| 36 separate 30-second clips | 205,058,948 | 199,096,404 | 2.91% |

We used a Ryzen 5 5600 and built both ZVELL versions with GCC and
`-O3 -march=native`. For full tracks we used two threads per encoder,
default ZVELL settings and FLAC `-5 --no-padding --no-seektable`.
We counted [whole file sizes](testing.md#compare-file-sizes), including metadata.
Every 0.2.0 file was smaller than its FLAC reference. Sample rate, bit depth,
channel count, frame count and SHA-256 of decoded PCM matched on all 189 tracks.

The clips cover seconds 51–81 of 36 recordings without tags or artwork.
Both versions also matched in size on each clip. The earlier 3.01% result
used [179 full tracks](testing.md#measurements-behind-this-beta).
The percentages depend on the recordings and the metadata.

### Pre-release checks and timings

The following tests used `0.1.0-beta.1.dev.7`. The codec and converter
sources are unchanged in 0.2.0 apart from the version string.

Four builds exchanged 836 files in each of 12 directions. We used GCC
with and without AVX, Clang and an Android ARM64 build. All 10,032 checks
passed for 372 WAV inputs and 232 FLAC inputs in both default and
`--exact` modes. Compressed bytes differed between PC and phone for
725 files. All decoded samples matched.

| Device and codec | Encode, 1 thread | Encode, 2 threads | Decode | Seek p50 / p95, µs |
|---|---:|---:|---:|---:|
| Ryzen 5 5600, ZVELL | 287.6× | 533.5× | 1,412.9× | 61 / 86 |
| Ryzen 5 5600, FLAC -5 | 339.4× | 629.8× | 1,100.8× | 164 / 291 |
| TECNO LF7n, ZVELL | 96.3× | 187.5× | 235.4× | 251 / 365 |
| TECNO LF7n, FLAC -5 | 112.1× | 210.3× | 269.3× | 454 / 819 |

We timed two passes over the 36 clips after one warm-up, alternating
codec order. Throughput is audio duration divided by elapsed time,
including process startup and PCM output to `/dev/null` during decoding.
The beta timings below excluded both from decoding. Seek times cover
4,608 requests per codec and device with the file already open.

Peak memory (RSS) in KiB includes the process and its libraries.

| Device and codec | Encode, 1 thread | Encode, 2 threads | Decode | Seek |
|---|---:|---:|---:|---:|
| Ryzen 5 5600, ZVELL | 3,608 | 3,976 | 2,596 | 2,956 |
| Ryzen 5 5600, FLAC -5 | 3,816 | 5,736 | 2,848 | 2,804 |
| TECNO LF7n, ZVELL | 4,864 | 5,232 | 3,424 | 3,464 |
| TECNO LF7n, FLAC -5 | 4,344 | 6,600 | 3,584 | 3,128 |

## ZVLG v2 compatibility

### Streaming metadata in 0.1.0-beta.1.dev.6

- On Linux x86-64, dev.5 and dev.6 produced identical ZVELL files for 372 WAV inputs and 233 FLAC inputs in both modes
  (838 comparisons).
- A synthetic RF64 with 10 GiB of JUNK chunks came back byte for byte with a 32 MiB address space limit per process. A
  FLAC with 256 large APPLICATION blocks matched exactly with `--exact`. After editing a tag beyond 4 GiB, the restored
  FLAC passed `flac -t`.
- On one track with a 989,762-byte picture block, median peak RSS fell from 3,902 to 3,020 KiB for `tags` (six runs per
  build) and from 5,468 to 3,716 KiB for `decode` to FLAC (three runs per build) between dev.5 and dev.6.
- On a Ryzen 5 5600 and a TECNO LF7n (Android 12, ARM64), all 629 test files came back byte for byte in both directions
  (240 FLAC with `--exact`, 384 RIFF, 5 RF64). Encoded packets differed in 49 cases. PCM and metadata matched
  throughout. Default conversion of FLAC files also preserved PCM, tags and pictures for all 232 combinations of bit
  depth and channel count.
- On the phone, the C API, seeking, four v6/v7 examples and 85 rejection tests passed. The CLI handled 65 MiB of
  metadata in WAV and FLAC. The default mode accepted all 1,024 FLAC blocks. `--exact` needed one free block for this
  sample.
- For the largest Android tests we used sparse files. A test wrapper skipped writes of zero-filled buffers. We compared
  every byte after restoration. Peak RSS for encoding and decoding was 4,336 and 4,216 KiB for RF64 with 10 GiB of
  metadata, and 20,896 and 4,420 KiB for FLAC (`--exact`, 256 APPLICATION blocks of 16,777,215 bytes each). Editing a tag
  beyond 4 GiB preserved the audio. A FLAC with a 4 GiB trailer matched exactly at 4,544 KiB peak RSS each way.
- On the track with the 989,762-byte picture block, median peak RSS on Android was 4,376 KiB for `tags` and 5,140 KiB
  for FLAC export.

### Byte-exact conversion in 0.1.0-beta.1.dev.5

- On Linux x86-64 the [suite](testing.md) passed in the portable and native builds and with ASan, LSan and UBSan. A
  RIFF file just below 4 GiB and 108 WAV/RF64 and 24 FLAC files from FFmpeg came back byte for byte. A FLAC seek table
  of 16,777,206 bytes exercised restoration across two APPLICATION blocks.
- A Ryzen 5 5600 and a TECNO LF7n (Android 12, ARM64, NDK r28c) exchanged 240 FLAC files encoded with `--exact`, 384
  RIFF files and 5 RF64 files. All 629 originals came back byte for byte in both directions. The compressed audio
  packets differed on 57 inputs. The metadata matched on all 629. All 232 FLAC channel/depth combinations also matched
  by PCM SHA-256. The phone passed the C and seek tests, four v6/v7 vectors and 32 rejection cases.
- On the PC, 8 full tracks at 16 bits and 8 at 24 bits totaled 544,525,109 bytes in their original FLAC files. Default
  ZVELL took 532,529,323 bytes, identical to dev.4. `--exact` took 534,664,462 bytes (+0.40% over default). All 16
  original file hashes matched after restoration, including six files with trailing bytes. We did not re-encode the
  inputs at a common FLAC level.
- On one 25,854,924-byte FLAC, median encoding times with `-j2` were 0.344 s in dev.4, 0.347 s in dev.5 and 0.826 s
  with `--exact`. We timed six runs per case after warm-up, rotating the order. The extra data took 125,735 bytes.

### WAV and RF64 in 0.1.0-beta.1.dev.4

- The [standard suite](testing.md) passed with GCC 16.2.1, with and without
  `-march=native`, and under ASan, UBSan and LSan. The optional 4 GiB test
  also passed on disk, including the second encoding from RF64.
- A separate 4,294,967,482-byte RF64 file came back byte for byte. It held
  268,435,459 stereo Float64 frames at 48 kHz, mostly silence, and a trailing
  iXML chunk. The same export worked without the RF64 source marker.
- FFmpeg 9.0.3 generated 54 RIFF and 54 RF64 inputs across nine layouts.
  The restored audio matched the raw input, including odd-length 8-bit and
  24-bit mono. Speaker assignments and extra chunks matched in all 108 files.
- Mutagen 1.48.1 read back a Cyrillic ID3 title and the original 119,628-byte
  PNG cover. Two FFmpeg files and the cover test also gave identical ZVELL
  and WAV bytes with and without OpenMP.
- Exactly 64 MiB of metadata fit in four blocks and survived export. An extra
  two bytes triggered an error and left no partial output.

### Multichannel and floating-point audio in 0.1.0-beta.1.dev.3

The local `0.1.0-beta.1.dev.3` build passed [the test suite](testing.md) with
GCC 16.2.1, with and without `-march=native`, and under ASan, UBSan and LSan.
All 372 WAV and C API combinations and all 232 FLAC combinations passed.

- FFmpeg 9.0.3 produced 54 WAV inputs across nine layouts from mono to 7.1.4.
  After conversion to ZVELL and back, the audio bytes and speaker assignments matched.
- The new decoder read 4 v6 and 228 v7 files from dev.2. The decoded PCM also
  matched after editing tags and writing v2.
- In a separate check, a Python script verified the v2 checksums and reassembled
  all 372 sample formats using dev.2 to decode individual packets. A build without
  OpenMP produced the same bytes as the two-thread build on these inputs.

These are correctness checks. The timings below cover the earlier stereo codec.

## 0.1.0-beta.1 on three devices

We started public versioning at `0.1.0-beta.1`. Its [codec.c](https://github.com/tomon-one/zvell/blob/v0.1.0-beta.1/codec.c)
was byte-for-byte identical to the one in our internal build `0.7.0-dev.27`.
Both used the **ZVLG v6** file format. The beta converter also added seek
points and 8 KiB of padding when exporting FLAC.

We ran the three-device tests below on the public beta. The
[179-track comparison and earlier two-device timings](testing.md#measurements-behind-this-beta)
come from a separate run with the internal build.

All three devices recovered the original PCM on all 36 stereo clips. Within each device,
one and two encoding threads produced identical ZVELL files. The inputs were
30 seconds each, taken from 0:51 to 1:21 of 36 tracks without tags. There were
23 clips at 16 bits and 13 at 24 bits, including two at 192 kHz.

### Encoding from FLAC and peak memory

Each cell gives audio seconds per elapsed second or peak process RSS in KiB.
Both tools read the same FLAC file after a warm read. We timed each process
from launch to exit, reversed the order on the second pass and divided 2,160
seconds by the total time per tool. RSS is the largest value from wait4.

| Device | Threads | ZVELL × | FLAC -5 × | ZVELL KiB | FLAC -5 KiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ryzen 5 5600 | 1 | 398 | 342 | 3584 | 3760 |
| Ryzen 5 5600 | 2 | 269 / 531 / 291 | 334 / 484 / 340 | 3988 | 5872 |
| Ryzen 5 7430U | 1 | 307 | 262 | 3576 | 4000 |
| Ryzen 5 7430U | 2 | 577 | 485 | 3924 | 5792 |
| Ryzen 5 7430U | 4 | 743 | 596 | 4308 | 7068 |
| TECNO LF7n | 1 | 103 | 117 | 4440 | 4360 |
| TECNO LF7n | 2 | 189 | 209 | 4880 | 6588 |

The desktop two-thread row shows three separate runs in order. The variation
is too large to draw a reliable conclusion about scaling on that PC.
Both Ryzen systems ran the same GCC x86-64-v3 binary. The laptop ran on AC
power without CPU pinning. Desktop encoding used CPUs 2 and 2–3. The phone
used CPUs 7 and 6–7, Android NDK 28.2 and Clang targeting ARMv8-A with CRC.

### Decoding and file sizes

| Device | ZVELL × | FLAC -5 × | FLAC -8 × | ZVELL bytes | FLAC -5 bytes | FLAC -8 bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen 5 5600 | 1522 | 1176 | 1041 | 199096404 | 205058948 | 203665121 |
| Ryzen 5 7430U | 1289 | 997 | 864 | 199096404 | 205058948 | 203665121 |
| TECNO LF7n | 389 | 487 | 465 | 199108637 | 205058948 | 203665163 |

[bench.c](../bench.c) reads each clip once to warm up, then rotates the three
formats for six passes. We report the median of the six whole-set speeds.
The two FLAC baselines use libFLAC 1.5.0 without padding or seek tables.
These are in-process decode timings. They exclude audio output and the cost of
encoding another FLAC. The 8 KiB reserved for editing tags on export does not
count toward ZVELL size.

### Repeat the tests

Run [the test suite](testing.md) first. It covers all 3,968 packet lengths
at both bit depths. The desktop and laptop also ran the Python suite.
The phone ran the C tests and the file comparisons above.

```sh
make bench
flac -5 --no-padding --no-seektable -o level5.flac track.flac
flac -8 --no-padding --no-seektable -o level8.flac track.flac
./zvell encode track.flac sample.zvell
./bench level5.flac level8.flac sample.zvell
```

Each line from the timed run contains a pass number, file name and elapsed
seconds. For a PCM comparison, run the following in a fresh directory with
the same files and executable. The output uses signed 32-bit samples in host
byte order. Allow space for both raw files.

```sh
./bench --pcm level5.flac > flac.pcm
./bench --pcm sample.zvell > zvell.pcm
cmp flac.pcm zvell.pcm
```

## Earlier experiments

These are historical runs on different inputs and builds. They provide context
for the design decisions. Only the tables above describe this three-device run.

- **First prototypes.** On 24 clips, including eight decoded from MP3, 0.1-dev
  took 132.47 MiB, FLAC -5 took 134.55 MiB, FLAC -8 took 133.17 MiB and
  WavPack normal took 135.35 MiB. This checks preservation of decoded MP3
  samples. It cannot restore information already lost to MP3. On 40 more
  clips, 0.2-dev decoded at 2,049× on the desktop and 609× on the phone.
- **Compression.** On 179 tracks, total bytes went from 5,582,991,777 in
  0.3.0 to 5,579,089,918 in 0.3.1, 5,550,477,145 in 0.4.0, 5,532,507,037 in
  0.4.1, 5,513,996,709 in 0.5.0, 5,510,946,667 in 0.5.1 and 5,487,191,867
  in 0.6.1. See [the full-track comparison](testing.md) for dev.27.
- **Prediction.** On ARM64, turning off delay search, local filtering and
  stereo prediction together made dev.24 packet encoding 55.84% faster but
  increased size by 0.903%. Sampling fewer candidates kept all three tools.
  Dev.27 reused residuals during packing. Its 179 desktop outputs matched dev.26.
- **Throughput.** On 179 tracks dev.9 decoded at 1,724× against 1,334× for
  FLAC -5 on the desktop. Dev.20 encoded from FLAC at 460× / 911× against
  408× / 790× with one / two threads. From predecoded PCM on 36 clips, dev.13
  encoded at 650× vs 544× on desktop and 142× vs 198× on ARM64.
- **Memory.** The ZVLG playback decoder used 32,360 bytes including PCM,
  plus 256 bytes on first seek and a shared 16 KiB table. Retained metadata
  and process overhead are separate. On 36 clips desktop decode RSS peaked at
  2,736 vs 2,848 KiB for FLAC -5. Phone peaks were 3,344 vs 3,428 KiB.
- **Seeking.** On four tracks with artwork, all 360 positions per device
  matched FLAC. Median time to first PCM was 0.252 ms on desktop and 0.650 ms
  on ARM64. The first seek to the end took 4.32 / 14.01 ms. Subsequent seeks
  took 0.097 / 0.391 ms at the median and 0.496 / 1.348 ms at p99.
- **Playback and power.** In a 120-second paced test neither decoder missed
  a block deadline. Phone p99 was 1.617 ms vs 2.357 ms for FLAC. In 210 seconds
  including 192 kHz, CPU time was 5.349 vs 5.268 s on ARM64 and 0.357 vs
  0.421 s on desktop. Phone power averaged 1.993 vs 2.003 W. Idle variation
  exceeded the difference. Battery life remains unverified.
- **Compatibility.** Earlier runs checked 1,338 fields and 172 pictures,
  exchanged 16-bit and 24-bit files between x86-64 and ARM64, and tested
  QEMU CPU profiles without AVX or BMI. On the desktop restricted to SSE4.2,
  dev.6 decoded at 1,042× vs 1,140× for FLAC -5. No physical Celeron test yet.
- **Robustness.** Earlier checks included 34,816 packet mutations with
  recalculated CRCs in 0.6.1, 20,742 LPC results, 16,642 rANS boundary cases,
  short and malformed inputs, ASan and UBSan. The original development probes
  and music collection are not bundled. The repeatable tests are linked above.
