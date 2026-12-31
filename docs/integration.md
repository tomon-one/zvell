[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](integration.ru.md)

# Add ZVELL playback to a C player

Build only `libzvell.a` if you already have an audio output layer. The library
needs a C11 compiler and the math library. The converter also needs libFLAC,
libmd and OpenMP. Include [zvell.h](../zvell.h) in your app.

When upgrading from 0.1.0-beta.1, rebuild the player with the 0.2.0 header
and library. The layout of `zvell_info` has changed, breaking ABI compatibility.
Size audio buffers using `info.channels` even if the player previously handled
only stereo.

## Decode one file

Save this as `player.c` next to the Makefile. The example writes headerless
PCM to standard output. Redirect it to a file as shown below. This lets you
check decoding before connecting an audio device.

```c
#include "zvell.h"
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 1;
    zvell_info info;
    zvell_stream *s = zvell_decoder_audio(file, &info);
    if (!s) {
        fclose(file);
        return 1;
    }

    int floating = zvell_is_float(s);
    size_t width = floating ? info.bits / 8 : sizeof(int32_t);
    void *pcm = malloc(info.channels * ZVELL_BLOCK * width);
    int frames = -1;
    if (pcm) {
        while ((frames = floating ? zvell_read_float(s, pcm, ZVELL_BLOCK)
                                  : zvell_read(s, pcm, ZVELL_BLOCK)) > 0) {
            size_t samples = info.channels * (size_t)frames;
            if (fwrite(pcm, width, samples, stdout) != samples) break;
        }
    }
    free(pcm);
    zvell_free(s);
    fclose(file);
    return frames != 0 || fflush(stdout) != 0;
}
```

```sh
make libzvell.a
cc -std=c11 -I. player.c libzvell.a -lm -o player
./player track.zvell > samples.raw
```

## Send samples to the player

Replace `fwrite` with a call to your audio queue. Configure the output with
`info.rate` Hz and `info.channels` channels. A mono frame contains one sample.
A stereo frame contains the left sample followed by the right sample.
For speaker routing, open the file with `zvell_decoder` and call
`zvell_channel_mask(s, &mask)` with a `uint32_t mask` before releasing metadata.
A return value of 1 means the mask is available. The [mask bits](https://www.rfc-editor.org/rfc/rfc9639.html#section-8.6.2)
give the speaker order from low to high. For example, 7.1 (`0x63F`) and
5.1.2 (`0x560F` with side and top front speakers) both use eight channels.
The mask for 7.1.4 is `0x2D63F`. Without a mask tag, the library uses
[FLAC order](https://www.rfc-editor.org/rfc/rfc9639.html#section-9.1.3) up to
eight channels, then zero. Leave unassigned channels unmapped.

- Allocate room for `info.channels * ZVELL_BLOCK` samples even for the last block.
  Pass the capacity in **frames**. Copy the data before the next read if your
  queue keeps a pointer.
- Use `zvell_is_float(s)` to distinguish Float32 from 32-bit integer PCM.
  `zvell_read_float` returns interleaved IEEE 754 samples in host byte order,
  four or eight bytes each. `zvell_read` returns signed, right-aligned `int32_t`
  samples. To normalize **integer** samples for playback, use
  `sample / (double)(1u << (info.bits - 1))`. The wrong reader returns −1.
- Read on a worker thread. A positive return gives the number of frames.
  Zero means the track ended. A negative return signals a decoding error.
  Stop playback on error and discard that buffer.

## Seek and read tags

Pause the decoding loop and discard queued audio from the old position.
For a position in seconds, multiply by `info.rate` and check that the resulting
frame index lies between zero and `info.frames`, inclusive. Call
`zvell_seek(s, frame)` on the same thread. A return value of 1 means the next
read starts at that frame. Seeking requires a seekable file.

In `zvell_info`, `metadata_size` is a 64-bit byte count and `format_version`
identifies the input file. Leave the latter at zero for new PCM input.
When importing a FLAC application, use `zvell_application_type(id)` for the
block type. This keeps user data distinct from reconstruction records.
Both readers check the entire metadata CRC on open. For tags and cover art
use `zvell_decoder`. It leaves `info.metadata` null and reads from the file
on demand. A pipe needs a temporary file for this. Use `zvell_decoder_audio`
if you need only audio and want to avoid that temporary file.

Call `zvell_tags(&info, callback, user)` and copy strings inside the callback.
A field can occur more than once. To inspect covers, start at `uint64_t pos = 0`
and call `zvell_metadata_block(&info, pos, &type, &size)` with two `unsigned`
outputs. A return value of 1 gives a block, 0 marks the end and −1 means an
error. Advance by `4 + size`. Type 6 holds a [FLAC picture](https://www.rfc-editor.org/rfc/rfc9639.html#section-8.8).
Use `zvell_read_metadata(&info, pos + 4, buf, n)` for its first `n <= size`
bytes. Check for 1 on success. Offsets are relative to the metadata area.
Make these calls on the decoder thread before `zvell_release_metadata(s)`
or `zvell_free(s)`. The caller closes the input after freeing the decoder.

## Encode PCM

Start with `zvell_info info = {0};`. Set `info.rate` to the input sample rate
in Hz (1–1,048,575). For a 48 kHz recording, use `info.rate = 48000;`.
Set `info.frames` to the exact frame count or leave it at zero if unknown.
For metadata, pass a buffer in `info.metadata`
and set `info.metadata_size`, or reuse a decoder's view until the encoder opens.
Set `info.channels` to 1–12. For integers set `info.bits` to 4–32. Call `zvell_encoder` on a
new seekable file opened with `fopen(path, "w+bx")`. Avoid append mode.
The encoder rewrites the header at offset zero when it finishes.
For each block, pass one array of signed, right-aligned
`int32_t` samples per channel to `zvell_write_planar(s, planes, info.channels, frames)`.
Use 1–3,968 frames per call. Check every write and call `zvell_finish` once.
Both return 1 on success. Free the stream and close the file even on failure.
Check the return value of `fclose` for delayed write errors.

For floats, set `info.bits` to 32 or 64 and use `zvell_encoder_float` and
`zvell_write_float(s, pcm, info.channels, frames)`. Pass interleaved IEEE 754
samples or their `uint32_t` or `uint64_t` bit patterns in host byte order.
The same frame limits and finish rules apply. To signal speaker positions,
include a `WAVEFORMATEXTENSIBLE_CHANNEL_MASK` Vorbis field in `info.metadata`.

The shorter `zvell_write(s, left, right, frames)` works for integer stereo.
For mono, pass `NULL` for the right channel. See [test_seek.c](../test_seek.c)
for working examples. To implement your own decoder, use the
[format specification](format.md).
