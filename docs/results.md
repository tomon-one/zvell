[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](results.ru.md)

# Test results

## 0.1.0-beta.1 on three devices

All three devices recovered the original PCM on all 36 clips. Within each device,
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
