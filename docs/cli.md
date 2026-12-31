[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](cli.ru.md)

# Working with files

Run these commands from the directory where you built ZVELL. Put paths with
spaces in quotes. Each command that writes a file needs a fresh output path.

## Convert a track

The encoder reads the channel count (1–8) and bit depth (4–32) from the FLAC
header. ZVELL 0.2.0 reads ZVLG v2, v6 and v7 and writes v2.
If your player uses the 0.1.0-beta.1 decoder, update it before converting
tracks or editing tags. That decoder supports only v6 stereo files.

```sh
./zvell encode -j2 track.flac two.zvell
./zvell decode two.zvell back.flac
```

Use `-j1` for one encoding thread or `-j2` for two. Without `-j`, ZVELL uses
the OpenMP setting `OMP_NUM_THREADS` if present, otherwise up to five threads.
The available CPU count caps the request. Decoding takes no thread option.

The percentage in the output compares the new file with the input to that
command. A minus sign means the output is smaller.

## Byte-exact FLAC

Use `--exact` when you need the original file checksum. Only `encode` needs
the flag. Use a converter with support for it in both directions.

```sh
./zvell encode --exact -j2 track.flac archive.zvell
./zvell decode archive.zvell copy.flac
cmp track.flac copy.flac
```

`cmp` exits silently with status 0 for identical files. Keep the original until
you have checked the copy. A tag edit changes the output file.

The extra pass records the original FLAC framing, prediction and residual
coding choices. This takes time and adds metadata. It stores the audio once.
The output includes the original STREAMINFO, seek table, encoder name and padding.
An older ZVELL file made without this information cannot recover it.

Use native FLAC starting with `fLaC`, with supported metadata and zero-filled
padding. Both the original metadata chain and the stored metadata, including
frame information, must fit in 1,024 blocks each. If exact recovery
is unavailable, encoding fails. Bytes after the last frame require a known
sample count and a matching nonzero PCM MD5. Restoring those bytes can also
reproduce a warning or error that `flac -t` reports on the original.

## WAV files

Use WAV for Float32, Float64 or more than eight channels. The converter selects
WAV by the `.wav`, `.wave` or `.rf64` extension on the input to `encode` or the output
of `decode`. Other names select FLAC. The converter refuses a FLAC export that
would require rounding samples or dropping channels.

```sh
./zvell encode mix.wav mix.zvell
./zvell decode mix.zvell restored.wav
cmp mix.wav restored.wav
```

Use little-endian [RIFF/WAVE](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/WAVE/WAVE.html)
or [RF64](https://tech.ebu.ch/docs/tech/tech3306v1_1.pdf#page=13) with one `fmt `
chunk followed by one `data` chunk. The same commands work above 4 GiB.
The converter writes RF64 when the RIFF size would overflow, when restoring
an RF64 source or when the output name ends in `.rf64`. RF64 input needs
a 28-byte `ds64` payload immediately after the WAVE identifier, with no table entries.
The ZVELL limit is 2³⁶ − 1 frames per file.

PCM uses 8, 16, 24 or 32 bits of storage. For other precisions, use
[WAVEFORMATEXTENSIBLE](https://learn.microsoft.com/en-us/windows/win32/api/mmreg/ns-mmreg-waveformatextensible)
with 4–32 valid bits aligned to the left and zero padding. Float samples take
32 or 64 bits. When the original layout is unavailable, export uses
WAVEFORMATEXTENSIBLE and the smallest whole-byte container for the samples.

The converter carries the speaker mask in `WAVEFORMATEXTENSIBLE_CHANNEL_MASK`.
WAV requires a complete assignment or a zero mask. Without a layout, a plain
multichannel WAV with more than two channels gets zero.

### What comes back with a WAV file?

`WAV → ZVELL → WAV` preserves every byte by default, including the original
`fmt `, sample storage width, headers, pad bytes and chunks after the audio.
This covers INFO tags, cue points, ID3 artwork, `bext`, `iXML` and unknown
chunks in their original order. Use `.wav` for the restored file. Forcing RF64
on a RIFF file or changing the speaker mask can change the header.

Large chunks span multiple metadata blocks. The speaker tag, original format
and RF64 marker also take up slots. Each non-audio WAV chunk uses a 32-bit
length. The converter rejects RF64 files with a nonempty `ds64` size table.
If the chunks need more than 1,024 blocks, encoding fails and removes the partial file.
The `tags`, `tag` and `untag` commands work on Vorbis comments. Embedded WAV
tags stay intact. Earlier conversions that discarded chunks require the
original WAV to recover them.

## Read and change tags

```sh
./zvell tags two.zvell
./zvell tag two.zvell tagged.zvell TITLE "Morning light"
./zvell tags tagged.zvell
./zvell untag tagged.zvell clean.zvell TITLE
```

The third command prints `TITLE=Morning light` along with the other fields.
Field names are case insensitive. `tag` replaces all values of the named
field with one value or adds the field if missing. `untag` removes all its values.
Both commands copy the audio without re-encoding it. For v6 and v7 input,
they update the header and packet checksums in the new v2 file.
Allow roughly one track's worth of free space for each copy.

## What survives a round trip?

ZVELL preserves the samples and their order, channel count, sample rate and
bit depth. It carries Vorbis comments, pictures, application blocks and cue sheets.
Keep the `WAVEFORMATEXTENSIBLE_CHANNEL_MASK` tag if present. It describes the
speaker layout. The converter rejects unsupported metadata types and inputs above
the limit of 1,024 retained blocks. Each payload can hold up to 16,777,215
bytes. A single FLAC picture, including its description, must fit in one block.
The [v2 header](format.md#file-header-and-metadata) uses an extended length
only when metadata reaches 4 GiB. Opening a track still reads every metadata
byte to check the CRC. Size and startup time both grow with large attachments.

If a FLAC contains several Vorbis comment blocks, ordinary conversion merges
the fields in order, including duplicates and empty values. If the combined
fields exceed one block, use `--exact` to preserve the original blocks.

Ordinary FLAC export uses level 5 and writes a new STREAMINFO. It keeps the stored
vendor string if replacing it would prevent the comment block from fitting.
For nonempty tracks, the seek table points to the frame containing each
ten-second mark, starting at zero. Several marks in one frame share an entry.
Above 932,067 entries the converter increases the spacing to fit one block.
It reserves 8 KiB for future tag edits. Both blocks are generated on export.
Bytes after the audio stream are outside the metadata guarantee.

For a [sample-by-sample check](testing.md), compare decoded PCM. To see the
metadata blocks in each file, run these commands.

```sh
metaflac --list track.flac
metaflac --list back.flac
```

## When a command fails

Exit code 0 means success. Code 2 indicates a usage error. Check `./zvell --help`.
For code 1, check the paths, available space and input format. For FLAC input,
run `flac -t track.flac`. For ZVELL, check that your decoder supports the file version.
Listing tags alone does not check the audio packets.

## Container metadata

These are optional APPLICATION blocks in [ZVLG v2](format.md#file-header-and-metadata).
Players can skip them. A converter must preserve them when editing tags.
Imported FLAC applications with the same IDs use type 126. Write them back as
type 2 verbatim. For WAV output, reuse an imported layout only if the `zvW2`
format matches the audio and all `zvW1` runs are valid. Otherwise use a fresh header.

**WAV.** After the four ASCII bytes `zvW2` come one flags byte, one byte for
the original audio pad (zero if absent), then the original 16, 18 or 40 bytes of
`fmt ` data. Validate the format against the stream and pack samples at that
storage width. Keep any existing `fact`. If a speaker mask edit forces a new
float WAV header, add `fact` if missing. Restore the `zvW1` chunks and
calculate RIFF and audio lengths from the result. The flags are zero for RIFF.
For RF64, bit 0 means the `ds64` sample count was zero. Bit 1 means `data` used
the literal size instead of `0xffffffff`. Bit 2 counts a final zero pad in the
declared audio length. It requires an odd audio size, a known frame count and
no following chunks. All other bits are zero.

**FLAC.** Concatenate consecutive `zvF1` payloads after removing the four-byte
ID from each. Each part except the last holds 16,777,211 bytes. The last holds
1 to 16,777,211 bytes. These blocks follow the retained FLAC metadata.
Integers below are big-endian and fields run most significant bit first.

1. Read `fLaC` and the original chain of four-byte FLAC metadata headers
   through the last-block flag. Read bodies here only for STREAMINFO and
   SEEKTABLE. Fill PADDING with zeros. For all other types use the next retained
   block of that type in the same order. Honor an edited comment length. If the
   first comment was added after `zvF1`, append it and move the last-block flag.
2. Until the ZVELL sample count is exhausted, read a 24-bit original frame
   length in bytes and a 16-bit sample count per channel. Read the original
   [FLAC frame](https://www.rfc-editor.org/rfc/rfc9639.html#section-9) header
   including CRC-8. In subframe order read each header, wasted-bit count,
   LPC precision, shift and coefficients, residual method, partition order,
   Rice parameters and escape widths where required by the subframe type.
3. Generate the missing bits from PCM using that channel assignment, wasted-bit
   shift and predictor. Insert constant, verbatim or warm-up samples and signed
   escape values or Rice-coded residuals in FLAC order. Zero-pad the FLAC frame
   to a byte boundary. Read and verify its original CRC-16, then skip zero bits
   up to the next byte in the stored record. Check both lengths.
4. If bytes remain, read the 32-bit trailer length. Zero introduces a 64-bit
   length that must exceed 4,294,967,295. In both cases the remaining bytes
   must match the declared length exactly. Copy them to the end of the FLAC.
