[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](integration.ru.md)

# Add ZVELL playback to a C player

Build only `libzvell.a` if you already have an audio output layer. The library
needs a C11 compiler and the math library. The FLAC, libmd and OpenMP
dependencies belong to the converter. Include [zvell.h](../zvell.h) in your app.

## Decode one file

Save this as `player.c` next to the Makefile. The example writes headerless
PCM to standard output. Redirect it to a file as shown below. This lets you
check decoding before connecting an audio device.

```c
#include "zvell.h"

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

    int32_t pcm[2 * ZVELL_BLOCK];
    int frames;
    while ((frames = zvell_read(s, pcm, ZVELL_BLOCK)) > 0) {
        size_t samples = 2 * (size_t)frames;
        if (fwrite(pcm, sizeof *pcm, samples, stdout) != samples) break;
    }
    zvell_free(s);
    fclose(file);
    return frames != 0 || fflush(stdout) != 0;
}
```

```sh
make libzvell.a
cc -std=c11 -I. player.c libzvell.a -lm -o player
./player track.zvell > samples.s32
```

## Send samples to the player

Replace `fwrite` with a call to your audio queue. Configure the output with
`info.rate` Hz and two channels. Each frame contains a left sample followed
by a right sample. A read of 100 frames gives you 200 samples.

- Allocate room for `2 * ZVELL_BLOCK` samples even when reading the last block.
  Pass the capacity in **frames**. Copy the data before the next read if your
  queue keeps a pointer.
- Each sample is a signed, right-aligned `int32_t` in host byte order. For
  floating-point playback, divide by `32768.0f` for 16 bits or `8388608.0f`
  for 24 bits. Treating the values as full-scale 32-bit PCM makes playback too quiet.
- Read on a worker thread. A positive return gives the number of frames.
  Zero means the track ended. A negative return signals a decoding error.
  Stop playback on error and discard that buffer.

## Seek and read tags

Pause the decoding loop and discard queued audio from the old position.
For a position in seconds, multiply by `info.rate` and check that the resulting
frame index lies between zero and `info.frames`, inclusive. Call
`zvell_seek(s, frame)` on the same thread. A return value of 1 means the next
read starts at that frame. Seeking requires a seekable file.

Use `zvell_decoder` instead of `zvell_decoder_audio` to retain metadata.
Call `zvell_tags(&info, callback, user)` and copy any strings you need inside
the callback. A field can occur more than once. After `zvell_release_metadata(s)`
or `zvell_free(s)`, the metadata pointer is invalid. The caller closes the file.

For an example of writing a stream, editing a tag and checking seek positions,
see [test_seek.c](../test_seek.c).
