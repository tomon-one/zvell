#ifndef ZVELL_H
#define ZVELL_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZVELL_VERSION "0.2.0"
#define ZVELL_FORMAT_VERSION 2 /* New writes. Decoders also read legacy v6/v7. */
#define ZVELL_BLOCK 3968
#define ZVELL_MAX_CHANNELS 12
#define ZVELL_LAYERS(bits) (((bits) + 23u) / 24u)
#define ZVELL_HEADER_SIZE 28u
#define ZVELL_MAX_BLOCKS 1024u
#define ZVELL_MAX_METADATA (ZVELL_MAX_BLOCKS * UINT64_C(0x1000003))
#define ZVELL_LITERAL_APPLICATION 126u

/* Version of the linked library. The returned string has static lifetime. */
const char *zvell_version(void);

typedef struct zvell_stream zvell_stream;

typedef struct {
    uint32_t rate;     /* Sample rate in Hz, 1..1048575 */
    unsigned bits;     /* 4..32 signed PCM, or 32/64 with zvell_encoder_float */
    unsigned channels; /* 1..ZVELL_MAX_CHANNELS, in source order */
    uint64_t frames;
    const uint8_t *metadata;
    uint64_t metadata_size;
    FILE *metadata_file; /* Borrowed ZVELL file if metadata is not in memory. */
    unsigned format_version; /* Decoder source version. Leave zero for new input. */
} zvell_info;

/* Copy a range or whole block without disturbing the audio cursor.
   Block iteration starts at offset 0. Return 1 for a block, 0 at the end,
   -1 on error. The payload begins four bytes after the supplied offset. */
int zvell_read_metadata(const zvell_info *info, uint64_t offset, void *data, size_t size);
int zvell_metadata_block(const zvell_info *info, uint64_t offset, unsigned *type, unsigned *size);
/* Type for a FLAC APPLICATION in v2. Reserved IDs need a literal copy. */
unsigned zvell_application_type(const uint8_t id[4]);

/* Use a new seekable binary file at offset zero (e.g. "w+bx"). The header
   must be rewritable. Append mode is unsupported. The caller closes both FILEs.
   Pass metadata in memory or from a decoder. The encoder consumes it on open.
   The CLI may stage it at ZVELL_HEADER_SIZE in the same readable output file.
   Set frames to the exact count or 0 if unknown.
   Write 1..ZVELL_BLOCK signed, right-aligned frames per call, then finish once.
   For mono, pass the samples in left and NULL in right. Stereo requires both.
   Write and finish return 1 on success. Free the stream even on failure. */
zvell_stream *zvell_encoder(FILE *output, const zvell_info *info);
/* One input array per channel. The count must match info.channels. */
int zvell_write_planar(zvell_stream *stream, const int32_t *const planes[],
                       unsigned channels, unsigned frames);
/* Convenience entry point for mono and stereo. */
int zvell_write(zvell_stream *stream, const int32_t *left, const int32_t *right,
                unsigned frames);
/* Float PCM uses interleaved IEEE 754 binary32 or binary64 in host byte order.
   Pass an array of float/double or the corresponding uint32_t/uint64_t bits.
   The codec copies the bits without floating-point conversions. */
zvell_stream *zvell_encoder_float(FILE *output, const zvell_info *info);
int zvell_write_float(zvell_stream *stream, const void *pcm, unsigned channels,
                      unsigned frames);
int zvell_finish(zvell_stream *stream);

/* Use zvell_read_metadata for file-backed data. The view is valid until
   zvell_release_metadata or zvell_free.
   Provide info.channels * ZVELL_BLOCK int32_t values. The entire
   buffer is scratch space, even for short packets or errors. Read returns
   the number of interleaved, signed, right-aligned frames, zero at clean
   EOF or -1 on error. */
zvell_stream *zvell_decoder(FILE *input, zvell_info *info);
/* Validate metadata without retaining it. All metadata fields are zero. */
zvell_stream *zvell_decoder_audio(FILE *input, zvell_info *info);
/* Check before choosing a reader. Integer and float readers reject mismatches. */
int zvell_is_float(const zvell_stream *stream);
/* Same frame capacity and return rules as zvell_read. Provide
   info.channels * ZVELL_BLOCK samples of info.bits / 8 bytes each. */
int zvell_read_float(zvell_stream *stream, void *pcm, unsigned capacity_frames);
/* Absolute frame in [0, info.frames]. A successful seek returns 1.
   The next read starts at that exact frame, including inside a packet.
   Requires a seekable FILE. Out-of-range positions leave the reader alone. */
int zvell_seek(zvell_stream *stream, uint64_t frame);
/* Visit every Vorbis comment in order, including repeated fields. Both
   strings are valid only during the callback. Use zvell_decoder for tags. */
typedef void (*zvell_tag_fn)(void *user, const char *name, const char *value);
int zvell_tags(const zvell_info *info, zvell_tag_fn visit, void *user);
/* Use with zvell_decoder before releasing metadata. Returns 1 for a valid
   speaker mask (zero means unassigned), 0 on missing metadata or bad tags. */
int zvell_channel_mask(const zvell_stream *stream, uint32_t *mask);
/* Replace a field (case insensitive) or remove it with value == NULL.
   Use separate, newly opened files. Output must allow rewriting the header.
   The caller closes both. */
int zvell_set_tag(FILE *input, FILE *output, const char *name, const char *value);
/* Release the metadata view and close any temporary backing file. */
void zvell_release_metadata(zvell_stream *stream);
int zvell_read(zvell_stream *stream, int32_t *pcm, unsigned capacity_frames);
void zvell_free(zvell_stream *stream);

#ifdef ZVELL_PARALLEL
/* Internal CLI pipeline. The output holds one int32_t plane per channel
   per layer. Integer input planes may occupy the last info.channels planes
   of this buffer. Keep interleaved floating-point input separate. */
#define ZVELL_WORK_PLANES(bits) ((bits) > 24 ? 7u : 5u)
unsigned zvell_pack_block(int32_t (*work)[ZVELL_BLOCK], const zvell_stream *writer,
                          uint64_t position, const int32_t *const planes[],
                          const void *float_pcm, unsigned n, uint8_t *out);
int zvell_append(zvell_stream *s, const void *packet, unsigned bytes, unsigned n);
#endif

#ifdef __cplusplus
}
#endif
#endif
