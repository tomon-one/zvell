[ZVELL](README.md) · 🇬🇧 English · [🇷🇺 Русский](CHANGELOG.ru.md)

# 0.2.0

**ZVLG v2 is an experimental file format.** Future versions may introduce
incompatible changes. Keep your original audio files.

Changes since [0.1.0-beta.1](https://github.com/tomon-one/zvell/releases/tag/v0.1.0-beta.1).

**Compatibility.** `encode`, `tag` and `untag` write [ZVLG v2](docs/format.md).
The 0.2.0 decoder reads v2, v6 and v7. The 0.1.0-beta.1 decoder reads only v6 stereo files.

## Added

- FLAC import and export support 1–8 channels of 4–32-bit integer PCM.
- [WAV and RF64](docs/cli.md#wav-files) import and export support 1–12 channels,
  including Float32 and Float64. With the original container and channel layout,
  ZVELL restores the entire file byte for byte, including the header, markers and padding.
- [`encode --exact`](docs/cli.md#byte-exact-flac) stores the encoding parameters
  of each FLAC frame. This requires an extra pass and increases file size.
  If tags remain unchanged, the original FLAC can be restored byte for byte.
  The default mode preserves PCM and user metadata.
- Removed the 64 MiB limit on total metadata. Metadata and reconstruction data
  share a limit of 1,024 blocks with up to 16,777,215 payload bytes each.

## Fixes

- Fixed an LPC prediction error that could change a sample at a 512-frame
  group boundary when decoding 16-bit or 24-bit PCM.
- When two commands write to the same path, a failed command no longer removes
  the other command’s output.
- FLAC export merges multiple Vorbis Comment blocks in field order, preserving
  duplicates and empty values. `--exact` retains the original blocks.
  Fixed export of maximum-size comment blocks.
- FLAC export keeps ten-second seek targets beyond 32,768 entries as long as
  the targets fit in one SEEKTABLE block.
- `--help` and `--version` return a nonzero exit status on stdout errors.
- The encoder checks the 1,024-block metadata limit before writing the header.
  For files opened in append mode, `zvell_finish` reports a failed header rewrite.

## Library changes

- The layout of `zvell_info` has changed. The new ABI requires applications
  to be rebuilt with the updated [zvell.h](zvell.h).
- Added multichannel PCM input and Float32 and Float64 I/O. The decoder buffer
  must hold `info.channels * ZVELL_BLOCK` samples.
- The decoder reads attachments on demand after verifying the metadata checksum.
  The new `zvell_metadata_block` and `zvell_read_metadata` functions provide
  access to individual blocks and their contents.

[Integration](docs/integration.md) · [ZVLG specification](docs/format.md) · [Tests](docs/testing.md)

<sub>Built long before daylight</sub>
