[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](cli.ru.md)

# Working with files

Run these commands from the directory where you built ZVELL. Put paths with
spaces in quotes. Each command that writes a file needs a fresh output path.

## Convert a track

```sh
./zvell encode -j2 track.flac two.zvell
./zvell decode two.zvell back.flac
```

Use `-j1` for one encoding thread or `-j2` for two. Without `-j`, ZVELL uses
the OpenMP setting `OMP_NUM_THREADS` if present, otherwise up to five threads.
The available CPU count caps the request. Decoding takes no thread option.

The percentage in the output compares the new file with the input to that
command. A minus sign means the output is smaller.

## Read and change tags

```sh
./zvell tags two.zvell
./zvell tag two.zvell tagged.zvell TITLE "Morning light"
./zvell tags tagged.zvell
./zvell untag tagged.zvell clean.zvell TITLE
```

The third command prints `TITLE=Morning light` along with the other fields.
Names are case insensitive. Editing copies the encoded audio into a new file.
Allow roughly one track's worth of free space for each copy.

## What survives a round trip?

ZVELL preserves the samples and their order, channel count, sample rate and
bit depth. It carries Vorbis comment fields, pictures, application blocks and
cue sheets. The converter rejects unsupported metadata types and inputs above
the limit of 1,024 retained blocks or 64 MiB of metadata.

The new FLAC uses compression level 5. Its encoder writes fresh STREAMINFO
and vendor information. For a nonempty track it builds a new seek table
with a target every 10 seconds, starting at zero. Each entry points to the
FLAC frame containing the target. The converter reserves 8 KiB for future tag
edits. Both blocks are generated on export and take no space in the ZVELL file.
Bytes after the audio stream are outside the metadata guarantee.

For an archive that must match the original file's checksum, keep that file.
For a [sample-by-sample check](testing.md), compare decoded PCM. To see the
metadata blocks in each file, run these commands.

```sh
metaflac --list track.flac
metaflac --list back.flac
```

## When a command fails

Exit code 0 means success. Code 2 indicates a usage error. Check `./zvell --help`.
For code 1, check the paths, available space and input format. For FLAC input,
run `flac -t track.flac`. For ZVELL, use the decoder that wrote that format.
Listing tags alone does not check the audio packets.
