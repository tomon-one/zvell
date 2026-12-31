#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include "zvell.h"
#include "flac_exact.h"

#include <FLAC/metadata.h>
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef ZVELL_PARALLEL
#ifndef _OPENMP
#error "ZVELL_PARALLEL requires OpenMP with taskwait depend"
#endif
#include <omp.h>
#include <md5.h>
#endif

enum { MAX_BLOCKS = ZVELL_MAX_BLOCKS };

#ifdef ZVELL_PARALLEL
typedef struct {
    int32_t (*pcm)[ZVELL_BLOCK];
    uint8_t *raw, *packed;
    unsigned bytes;
} slot;
#endif

typedef struct {
    zvell_stream *writer;
    zvell_info info;
    uint64_t frames;
#ifdef ZVELL_PARALLEL
    slot *ring;
    int32_t (*workers)[ZVELL_BLOCK];
    unsigned next, slots;
    uint64_t submitted;
    int write_failed;
    MD5_CTX md5;
    uint8_t expected[16];
#endif
    int32_t (*pending)[ZVELL_BLOCK];
    unsigned filled;
    unsigned blocks, comments;
    unsigned wav_bytes;
    int floating;
    int has_md5;
    int trailing;
    int failed;
} conversion;

static int keep_block(unsigned type)
{
    return type == FLAC__METADATA_TYPE_VORBIS_COMMENT || type == FLAC__METADATA_TYPE_PICTURE ||
           type == FLAC__METADATA_TYPE_APPLICATION || type == FLAC__METADATA_TYPE_CUESHEET;
}

static void put_be32(uint8_t *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        dst[i] = (uint8_t)(value >> (24 - 8 * i));
}

static void put_le(uint8_t *p, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

/* libFLAC's raw block writer counts the header against the payload limit.
   Serialize the counted byte strings directly to keep all 24 bits usable. */
static int copy_comment(FILE *out, const FLAC__StreamMetadata *block)
{
    const FLAC__StreamMetadata_VorbisComment *vc = &block->data.vorbis_comment;
    uint8_t h[4];
    put_be32(h, 0x84000000u | block->length);
    if (fwrite(h, 1, 4, out) != 4 || block->length < 8)
        return 0;
    unsigned remaining = block->length - 4;
    for (unsigned i = 0; i <= vc->num_comments; ++i) {
        const FLAC__StreamMetadata_VorbisComment_Entry *entry =
            i ? vc->comments + i - 1 : &vc->vendor_string;
        if (remaining < 4 || entry->length > remaining - 4)
            return 0;
        put_le(h, entry->length, 4);
        if (fwrite(h, 1, 4, out) != 4 ||
            (entry->length && fwrite(entry->entry, 1, entry->length, out) != entry->length))
            return 0;
        remaining -= entry->length + 4;
        if (!i) {
            put_le(h, vc->num_comments, 4);
            if (fwrite(h, 1, 4, out) != 4)
                return 0;
        }
    }
    return !remaining;
}

/* Ask libFLAC to serialize just the picture descriptor. The image is
   already present in the callback and can go straight to its destination. */
static int copy_block(FILE *out, const FLAC__StreamMetadata *block)
{
    if (block->type == FLAC__METADATA_TYPE_VORBIS_COMMENT)
        return copy_comment(out, block);
    if (block->type == FLAC__METADATA_TYPE_APPLICATION) {
        uint8_t h[4];
        const FLAC__StreamMetadata_Application *app = &block->data.application;
        unsigned type = zvell_application_type(app->id);
        put_be32(h, ((0x80u | type) << 24) | block->length);
        return block->length >= 4 && fwrite(h, 1, 4, out) == 4 && fwrite(app->id, 1, 4, out) == 4 &&
               (block->length == 4 || fwrite(app->data, 1, block->length - 4, out) == block->length - 4);
    }
    FLAC__StreamMetadata header = *block;
    uint32_t image = 0;
    if (block->type == FLAC__METADATA_TYPE_PICTURE) {
        image = block->data.picture.data_length;
        if (image > header.length || header.length - image < 32)
            return 0;
        header.length -= image;
        header.data.picture.data_length = 0;
    }
    uint8_t *raw = FLAC__metadata_object_get_raw(&header);
    if (!raw)
        return 0;
    put_be32(raw, ((0x80u | block->type) << 24) | block->length);
    if (image)
        put_be32(raw + header.length, image);
    size_t size = header.length + 4;
    int ok = fwrite(raw, 1, size, out) == size;
    free(raw);
    return ok && (!image || fwrite(block->data.picture.data, 1, image, out) == image);
}

static void on_metadata(const FLAC__StreamDecoder *decoder, const FLAC__StreamMetadata *block,
                        void *user)
{
    (void)decoder;
    conversion *ctx = user;
    if (ctx->failed)
        return;
    if (block->type == FLAC__METADATA_TYPE_STREAMINFO) {
        const FLAC__StreamMetadata_StreamInfo *si = &block->data.stream_info;
#ifdef ZVELL_PARALLEL
        memcpy(ctx->expected, si->md5sum, sizeof ctx->expected);
#endif
        ctx->info.rate = si->sample_rate;
        ctx->info.bits = si->bits_per_sample;
        ctx->info.channels = si->channels;
        ctx->info.frames = si->total_samples;
        ctx->has_md5 = memcmp(si->md5sum, (uint8_t[16]){0}, 16) != 0;
        return;
    }
    if (block->type == FLAC__METADATA_TYPE_PADDING || block->type == FLAC__METADATA_TYPE_SEEKTABLE)
        return;

    unsigned length = block->length + 4;
    if (!keep_block(block->type) || ++ctx->blocks > MAX_BLOCKS ||
        length > ZVELL_MAX_METADATA - ctx->info.metadata_size) {
        ctx->failed = 1;
        return;
    }
    if (!copy_block(ctx->info.metadata_file, block)) {
        ctx->failed = 1;
        return;
    }
    ctx->info.metadata_size += length;
    ctx->comments += block->type == FLAC__METADATA_TYPE_VORBIS_COMMENT;
}

static void on_error(const FLAC__StreamDecoder *decoder, FLAC__StreamDecoderErrorStatus status,
                     void *user)
{
    (void)decoder;
    conversion *ctx = user;
    if (status == FLAC__STREAM_DECODER_ERROR_STATUS_LOST_SYNC && ctx->has_md5 &&
        ctx->frames && ctx->frames == ctx->info.frames) {
        ctx->trailing = 1;
        return;
    }
    if (!ctx->failed)
        fprintf(stderr, "FLAC: %s\n", FLAC__StreamDecoderErrorStatusString[status]);
    ctx->failed = 1;
}

#ifdef ZVELL_PARALLEL
/* FLAC hashes signed, interleaved PCM in little-endian order. */
static void interleave_pcm(slot *job, unsigned n, unsigned bits, unsigned channels)
{
    uint8_t *raw = job->raw;
    for (unsigned i = 0; i < n; ++i) {
        for (unsigned ch = 0; ch < channels; ++ch) {
            uint32_t sample = (uint32_t)job->pcm[ch][i];
            *raw++ = (uint8_t)sample;
            if (bits > 8)
                *raw++ = (uint8_t)(sample >> 8);
            if (bits > 16)
                *raw++ = (uint8_t)(sample >> 16);
            if (bits > 24)
                *raw++ = (uint8_t)(sample >> 24);
        }
    }
}
#endif

static int submit(conversion *ctx)
{
    unsigned n = ctx->filled;
    ctx->filled = 0;
#ifdef ZVELL_PARALLEL
    if (ctx->ring) {
        slot *job = ctx->ring + ctx->next;
        ctx->next = (ctx->next + 1) % ctx->slots;
        uint64_t position = ctx->submitted;
        ctx->submitted += n;
        unsigned bits = ctx->info.bits, channels = ctx->info.channels;
#pragma omp task firstprivate(job, ctx, bits, channels, position, n) depend(out: job[0])
        {
            /* No scheduling point until the packet is copied. Each thread
               reuses one scratch buffer across independent queue entries. */
            int32_t (*work)[ZVELL_BLOCK] = ctx->workers + omp_get_thread_num() * ZVELL_WORK_PLANES(bits);
            const int32_t *planes[ZVELL_MAX_CHANNELS];
            if (!ctx->floating)
                for (unsigned c = 0; c < channels; ++c)
                    planes[c] = job->pcm[c];
            if (ctx->has_md5)
                interleave_pcm(job, n, bits, channels);
            job->bytes = zvell_pack_block(work, ctx->writer, position, planes, job->pcm, n, job->packed);
        }
        /* The stream dependency serializes both the digest and the file. */
#pragma omp task firstprivate(job, ctx, n, bits, channels) depend(inout: job[0], ctx->write_failed)
        {
            if (!ctx->write_failed) {
                if (ctx->has_md5)
                    MD5Update(&ctx->md5, job->raw, channels * n * ((bits + 7) / 8));
                if (!zvell_append(ctx->writer, job->packed, job->bytes, n))
                    ctx->write_failed = 1;
            }
        }
        return 1;
    }
#endif
    if (ctx->floating)
        return zvell_write_float(ctx->writer, ctx->pending, ctx->info.channels, n);
    const int32_t *planes[ZVELL_MAX_CHANNELS];
    for (unsigned c = 0; c < ctx->info.channels; ++c)
        planes[c] = ctx->pending[c];
    return zvell_write_planar(ctx->writer, planes, ctx->info.channels, n);
}

static int32_t (*next_buffer(conversion *ctx))[ZVELL_BLOCK]
{
#ifdef ZVELL_PARALLEL
    if (ctx->ring) {
        slot *job = ctx->ring + ctx->next;
        if (!ctx->filled) {
#pragma omp taskwait depend(in: job[0])
        }
        return job->pcm;
    }
#endif
    return ctx->pending;
}

static FLAC__StreamDecoderWriteStatus on_pcm(const FLAC__StreamDecoder *decoder,
        const FLAC__Frame *frame, const FLAC__int32 *const samples[], void *user)
{
    (void)decoder;
    conversion *ctx = user;
    const FLAC__FrameHeader *h = &frame->header;
    if (ctx->failed || ctx->trailing || h->channels != ctx->info.channels ||
        h->sample_rate != ctx->info.rate || h->bits_per_sample != ctx->info.bits)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    for (unsigned i = 0; i < h->blocksize;) {
        unsigned n = h->blocksize - i;
        if (n > ZVELL_BLOCK - ctx->filled)
            n = ZVELL_BLOCK - ctx->filled;
        int32_t (*pcm)[ZVELL_BLOCK] = next_buffer(ctx);
        for (unsigned ch = 0; ch < h->channels; ++ch)
            memcpy(pcm[ch] + ctx->filled, samples[ch] + i, n * sizeof(int32_t));
        ctx->filled += n;
        i += n;
        if (ctx->filled == ZVELL_BLOCK && !submit(ctx))
            return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }
    ctx->frames += h->blocksize;
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

/* Keep IEEE words as integers, including on big endian. */
static const uint8_t wave_guid_tail[14] = {0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};

enum { WAVE_RIFF = 1, WAVE_RF64 = 2, WAVE_PART = 0xffffff - 5 };

static int wave_path(const char *path)
{
    const char *p = strrchr(path, '.');
    if (p && !strcasecmp(p, ".rf64"))
        return WAVE_RF64;
    return p && (!strcasecmp(p, ".wav") || !strcasecmp(p, ".wave")) ? WAVE_RIFF : 0;
}

static uint64_t le(const uint8_t *p, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= (uint64_t)p[i] << (8 * i);
    return value;
}

static int wave_mask(uint32_t mask, unsigned channels)
{
    if (!mask)
        return 1;
    if (mask > 0x3ffff)
        return 0;
    unsigned count = 0;
    for (; mask; mask &= mask - 1)
        ++count;
    return count == channels;
}

static int wave_format(conversion *ctx, const uint8_t *fmt, unsigned size, uint32_t *layout)
{
    if (size != 16 && size != 18 && size != 40)
        return 0;
    zvell_info *info = &ctx->info;
    unsigned type = (unsigned)le(fmt, 2), width = (unsigned)le(fmt + 14, 2);
    info->channels = (unsigned)le(fmt + 2, 2);
    info->rate = (uint32_t)le(fmt + 4, 4);
    info->bits = width;
    ctx->wav_bytes = width / 8;
    unsigned align = ctx->wav_bytes * info->channels;
    if (!info->channels || info->channels > ZVELL_MAX_CHANNELS || !info->rate || info->rate > 1048575 ||
        !width || width % 8 || width > 64 || le(fmt + 12, 2) != align ||
        le(fmt + 8, 4) != info->rate * align || (size > 16 && le(fmt + 16, 2) != size - 18))
        return 0;
    int extended = type == 0xfffe;
    uint32_t mask = 0;
    if (extended) {
        if (size != 40 || memcmp(fmt + 26, wave_guid_tail, 14))
            return 0;
        type = (unsigned)le(fmt + 24, 2);
        info->bits = (unsigned)le(fmt + 18, 2);
        mask = (uint32_t)le(fmt + 20, 4);
    }
    ctx->floating = type == 3;
    if (ctx->floating ? ((width != 32 && width != 64) || info->bits != width) :
        (type != 1 || width > 32 || info->bits < 4 || info->bits > width))
        return 0;
    if (!wave_mask(mask, info->channels))
        return 0;
    if (layout) {
        *layout = extended || info->channels > 2 ? mask : info->channels == 1 ? 4 : 3;
        return 1;
    }
    if (extended || info->channels > 2) {
        /* A single Vorbis field. Keep explicit zero distinct from a missing mask. */
        char tag[64];
        unsigned len = (unsigned)snprintf(tag, sizeof tag, "WAVEFORMATEXTENSIBLE_CHANNEL_MASK=0x%X", mask);
        uint8_t h[16] = {0};
        if (len >= sizeof tag)
            return 0;
        put_be32(h, 0x84000000u | (12 + len));
        put_le(h + 8, 1, 4);
        put_le(h + 12, len, 4);
        if (fwrite(h, 1, 16, info->metadata_file) != 16 ||
            fwrite(tag, 1, len, info->metadata_file) != len)
            return 0;
        info->metadata_size = 16 + len;
    }
    return 1;
}

/* Save the three runs of chunks around fmt and data, including their pad
   bytes. A run can span several 24-bit FLAC APPLICATION payloads. */
typedef struct { uint64_t start, size; } wave_range;
enum { WAVE_UNKNOWN_COUNT = 1, WAVE_LITERAL_SIZE = 2, WAVE_PADDED_SIZE = 4 };
typedef struct {
    uint8_t fmt[40], flags, pad;
    unsigned size;
} wave_source;

static int save_wave_chunks(FILE *file, conversion *ctx, const wave_range ranges[3],
                            int rf64, const wave_source *source)
{
    FILE *out = ctx->info.metadata_file;
    uint64_t blocks = (ctx->info.metadata_size != 0) + rf64 + 1;
    for (unsigned i = 0; i < 3; ++i)
        blocks += (ranges[i].size + WAVE_PART - 1) / WAVE_PART;
    if (blocks > MAX_BLOCKS) {
        fprintf(stderr, "WAV requires more than %u metadata blocks.\n", (unsigned)MAX_BLOCKS);
        return 0;
    }
    uint8_t p[50];
    put_be32(p, 0x82000000u | (6 + source->size));
    memcpy(p + 4, "zvW2", 4);
    p[8] = source->flags;
    p[9] = source->pad;
    memcpy(p + 10, source->fmt, source->size);
    if (fwrite(p, 1, 10 + source->size, out) != 10 + source->size)
        return 0;
    memcpy(p + 4, "zvW1", 4);
    if (rf64) {
        put_be32(p, 0x82000005u);
        p[8] = 3;
        if (fwrite(p, 1, 9, out) != 9)
            return 0;
    }
    for (unsigned i = 0; i < 3; ++i) {
        uint64_t left = ranges[i].size;
        if (left && fseeko(file, (off_t)ranges[i].start, SEEK_SET))
            return 0;
        while (left) {
            unsigned n = left < WAVE_PART ? (unsigned)left : WAVE_PART;
            put_be32(p, 0x82000000u | (5 + n));
            p[8] = (uint8_t)i;
            if (fwrite(p, 1, 9, out) != 9)
                return 0;
            left -= n;
            while (n) {
                uint8_t buf[32768];
                unsigned k = n < sizeof buf ? n : sizeof buf;
                if (fread(buf, 1, k, file) != k || fwrite(buf, 1, k, out) != k)
                    return 0;
                n -= k;
            }
        }
    }
    off_t end = ftello(out);
    if (end < ZVELL_HEADER_SIZE)
        return 0;
    ctx->info.metadata_size = (uint64_t)end - ZVELL_HEADER_SIZE;
    return 1;
}

static int wave_header(FILE *file, conversion *ctx)
{
    uint8_t h[12];
    wave_source source = {0};
    if (fseeko(file, 0, SEEK_END))
        return 0;
    off_t length = ftello(file);
    if (length < 12 || fseeko(file, 0, SEEK_SET) || fread(h, 1, 12, file) != 12 ||
        memcmp(h + 8, "WAVE", 4))
        return 0;
    uint64_t end = (uint64_t)length, pos = 12, data = 0, bytes = 0, frames = 0;
    int rf64 = !memcmp(h, "RF64", 4);
    if (rf64) {
        /* RF64 with a single 64-bit data size and no size table. */
        uint8_t ds[36];
        if (le(h + 4, 4) != UINT32_MAX || fread(ds, 1, sizeof ds, file) != sizeof ds ||
            memcmp(ds, "ds64", 4) || le(ds + 4, 4) != 28 || le(ds + 8, 8) != end - 8 ||
            le(ds + 32, 4) != 0)
            return 0;
        bytes = le(ds + 16, 8);
        frames = le(ds + 24, 8);
        if (!frames)
            source.flags |= WAVE_UNKNOWN_COUNT;
        pos += sizeof ds;
    } else if (memcmp(h, "RIFF", 4) || le(h + 4, 4) != end - 8)
        return 0;
    wave_range ranges[3] = {{pos, 0}};
    while (pos < end) {
        if (end - pos < 8 || fseeko(file, (off_t)pos, SEEK_SET) || fread(h, 1, 8, file) != 8)
            return 0;
        uint64_t size = le(h + 4, 4);
        int audio = !memcmp(h, "data", 4);
        if (audio && rf64) {
            if (size != UINT32_MAX && size != bytes)
                return 0;
            if (size != UINT32_MAX)
                source.flags |= WAVE_LITERAL_SIZE;
            size = bytes;
        }
        pos += 8;
        if (size > end - pos || size + (size & 1) > end - pos)
            return 0;
        if (!memcmp(h, "fmt ", 4)) {
            if (ctx->wav_bytes || size > sizeof source.fmt ||
                fread(source.fmt, 1, (size_t)size, file) != size ||
                !wave_format(ctx, source.fmt, (unsigned)size, NULL))
                return 0;
            source.size = (unsigned)size;
            ranges[0].size = pos - 8 - ranges[0].start;
            ranges[1].start = pos + size;
        } else if (audio) {
            unsigned align = ctx->info.channels * ctx->wav_bytes;
            if (data || !align)
                return 0;
            /* FFmpeg can include the final pad byte in ds64.dataSize. Only
               accept it when the frame count and a zero pad agree exactly. */
            if (frames && size && !(size & 1) && size == end - pos &&
                (size - 1) % align == 0 && frames == (size - 1) / align) {
                if (fseeko(file, -1, SEEK_END) || fgetc(file) != 0)
                    return 0;
                source.flags |= WAVE_PADDED_SIZE;
                --size;
            }
            if (size % align || (frames && frames != size / align))
                return 0;
            if ((size & 1) && (fseeko(file, (off_t)(pos + size), SEEK_SET) ||
                              fread(&source.pad, 1, 1, file) != 1))
                return 0;
            data = pos;
            ctx->info.frames = size / align;
            ranges[1].size = pos - 8 - ranges[1].start;
            ranges[2].start = pos + size + (size & 1);
        } else if (!memcmp(h, "ds64", 4))
            return 0;
        pos += size + (size & 1);
    }
    ranges[2].size = end - ranges[2].start;
    return data && save_wave_chunks(file, ctx, ranges, rf64, &source) &&
           !fseeko(file, (off_t)data, SEEK_SET);
}

static int read_wave(FILE *file, conversion *ctx)
{
    unsigned channels = ctx->info.channels, step = ctx->wav_bytes, bits = ctx->info.bits;
    unsigned pad = 8 * step - bits;
    uint8_t raw[128 * ZVELL_MAX_CHANNELS * 8];
    for (uint64_t left = ctx->info.frames; left;) {
        int32_t (*pcm)[ZVELL_BLOCK] = next_buffer(ctx);
        unsigned n = left < ZVELL_BLOCK ? (unsigned)left : ZVELL_BLOCK;
        for (unsigned start = 0; start < n; start += 128) {
            unsigned count = n - start < 128 ? n - start : 128;
            unsigned bytes = count * channels * step;
            if (fread(raw, 1, bytes, file) != bytes)
                return 0;
            for (unsigned j = 0; j < count * channels; ++j) {
                uint64_t v = le(raw + j * step, step);
                if (ctx->floating) {
                    uint8_t *dst = (uint8_t *)pcm + (start * channels + j) * step;
                    if (step == 8)
                        memcpy(dst, &v, 8);
                    else {
                        uint32_t word = (uint32_t)v;
                        memcpy(dst, &word, 4);
                    }
                } else {
                    if (v & ((1u << pad) - 1))
                        return 0;
                    uint32_t sign = 1u << (bits - 1);
                    uint32_t code = (uint32_t)v >> pad;
                    if (step > 1)
                        code ^= sign;
                    pcm[j % channels][start + j / channels] = (int32_t)((int64_t)code - sign);
                }
            }
        }
        ctx->filled = n;
        if (!submit(ctx))
            return 0;
        left -= n;
    }
    return 1;
}

/* Some encoders split Vorbis comments. Keep the first block's position,
   concatenate the counted fields, and leave all other blocks in order.
   Only split inputs need a temporary metadata stream. */
static int merge_comments(zvell_info *info, FILE **scratch)
{
    struct { uint64_t start; unsigned bytes; } fields[MAX_BLOCKS];
    unsigned seen = 0, count = 0, entries = 0, size = 8;
    for (uint64_t pos = 0; pos < info->metadata_size;) {
        unsigned type, n;
        if (++seen > MAX_BLOCKS || zvell_metadata_block(info, pos, &type, &n) != 1)
            return 0;
        if (type == 4) {
            uint8_t h[4];
            if (n < 8 || !zvell_read_metadata(info, pos + 4, h, 4))
                return 0;
            unsigned vendor = (unsigned)le(h, 4);
            if (vendor > n - 8 || !zvell_read_metadata(info, pos + 8 + vendor, h, 4))
                return 0;
            unsigned bytes = n - 8 - vendor;
            if (bytes > 0xffffff - size) {
                fprintf(stderr, "Combined tags exceed one FLAC block. Use --exact to keep separate blocks.\n");
                return 0;
            }
            if (le(h, 4) > bytes / 4)
                return 0;
            entries += (unsigned)le(h, 4);
            size += bytes;
            fields[count].start = pos + 12 + vendor;
            fields[count++].bytes = bytes;
        }
        pos += 4 + n;
    }
    if (count < 2)
        return 1;
    FILE *file = *scratch = tmpfile();
    if (!file || fseek(file, ZVELL_HEADER_SIZE, SEEK_SET))
        return 0;
    int written = 0;
    for (uint64_t pos = 0; pos < info->metadata_size;) {
        unsigned type, n;
        if (zvell_metadata_block(info, pos, &type, &n) != 1)
            return 0;
        if (type != 4) {
            if (!flac_copy_metadata(file, info, pos, n + 4))
                return 0;
        } else if (!written) {
            uint8_t h[12] = {0};
            put_be32(h, 0x84000000u | size);
            put_le(h + 8, entries, 4);
            if (fwrite(h, 1, sizeof h, file) != sizeof h)
                return 0;
            for (unsigned i = 0; i < count; ++i)
                if (!flac_copy_metadata(file, info, fields[i].start, fields[i].bytes))
                    return 0;
            written = 1;
        }
        pos += 4 + n;
    }
    off_t end = ftello(file);
    if (end < ZVELL_HEADER_SIZE || fflush(file))
        return 0;
    info->metadata_file = file;
    info->metadata_size = (uint64_t)end - ZVELL_HEADER_SIZE;
    return 1;
}

static int encode(const char *path, FILE *out, int wave, int exact)
{
    if (fseeko(out, ZVELL_HEADER_SIZE, SEEK_SET))
        return 0;
    FILE *wav = wave ? fopen(path, "rb") : NULL;
    FLAC__StreamDecoder *reader = wave ? NULL : FLAC__stream_decoder_new();
    if (!reader && !wav)
        return 0;
    conversion ctx = {0};
    ctx.info.metadata_file = out;
    FILE *merged = NULL;
    int ok = 0;
    bool library_md5 = true;
#ifdef ZVELL_PARALLEL
    unsigned threads = (unsigned)omp_get_num_threads();
    if (threads > 1) {
        ctx.slots = 2 * threads + (threads < 4 ? 2 * threads : 8);
        ctx.ring = malloc(ctx.slots * sizeof(slot));
    }
    if (ctx.ring) {
        MD5Init(&ctx.md5);
        library_md5 = false;
    }
#endif
    if (wav) {
        if (!wave_header(wav, &ctx)) {
            fprintf(stderr, "Invalid or unsupported RIFF/RF64 WAV file.\n");
            goto done;
        }
    } else if (!FLAC__stream_decoder_set_md5_checking(reader, library_md5) ||
        !FLAC__stream_decoder_set_metadata_respond_all(reader) ||
        FLAC__stream_decoder_init_file(reader, path, on_pcm, on_metadata, on_error, &ctx)
            != FLAC__STREAM_DECODER_INIT_STATUS_OK ||
        !FLAC__stream_decoder_process_until_end_of_metadata(reader) || ctx.failed)
        goto done;
    unsigned channels = ctx.info.channels, bits = ctx.info.bits;
    if (!wav && (!channels || channels > 8 || bits < 4 || bits > 32)) {
        fprintf(stderr, "Expected 1-8 FLAC channels with 4-32 bits per sample.\n");
        goto done;
    }
    if (exact && !wav && !flac_capture_exact(path, &ctx.info, ctx.blocks)) {
        fprintf(stderr, "Cannot preserve this FLAC exactly. Check the stream and metadata limits.\n");
        goto done;
    }
    if (!exact && ctx.comments > 1 &&
        (!merge_comments(&ctx.info, &merged) || fseek(out, 0, SEEK_SET) || ftruncate(fileno(out), 0)))
        goto done;
    size_t pcm_bytes = channels * sizeof *ctx.pending * (bits == 64 ? 2 : 1);
#ifdef ZVELL_PARALLEL
    if (ctx.ring) {
        /* Pack from the front, with input at the back. Each layer fits
           in one plane per channel. For wide PCM, after f channels the
           next high packet ends at most at plane 2*f + pair_width, no
           later than its still-needed input at plane channels + f. */
        size_t raw_bytes = ctx.has_md5 ? channels * ZVELL_BLOCK * ((bits + 7) / 8) : 0;
        size_t extra = ctx.floating ? channels * sizeof *ctx.pending * ZVELL_LAYERS(bits)
                                    : bits > 24 ? pcm_bytes : 0;
        size_t stride = extra + pcm_bytes + raw_bytes;
        ctx.workers = malloc(threads * ZVELL_WORK_PLANES(bits) * sizeof *ctx.workers);
        ctx.pending = calloc(ctx.slots, stride);
        if (!ctx.workers || !ctx.pending)
            goto done;
        for (unsigned i = 0; i < ctx.slots; ++i) {
            uint8_t *start = (uint8_t *)ctx.pending + i * stride;
            ctx.ring[i].packed = start;
            ctx.ring[i].pcm = (int32_t (*)[ZVELL_BLOCK])(start + extra);
            ctx.ring[i].raw = start + extra + pcm_bytes;
        }
    } else
#endif
    {
        ctx.pending = malloc(pcm_bytes);
        if (!ctx.pending)
            goto done;
    }
    ctx.writer = ctx.floating ? zvell_encoder_float(out, &ctx.info) : zvell_encoder(out, &ctx.info);
    if (merged) {
        fclose(merged);
        merged = NULL;
    }
    if (ctx.writer)
        ok = wav ? read_wave(wav, &ctx) :
             FLAC__stream_decoder_process_until_end_of_stream(reader) &&
             !ctx.failed && FLAC__stream_decoder_finish(reader) && (!ctx.filled || submit(&ctx));
done:
#ifdef ZVELL_PARALLEL
    if (ctx.ring) {
#pragma omp taskwait
        uint8_t digest[16];
        MD5Final(digest, &ctx.md5);
        free(ctx.ring);
        if (ctx.write_failed)
            ok = 0;
        if (ok && ctx.has_md5 && memcmp(ctx.expected, digest, sizeof digest)) {
            fprintf(stderr, "FLAC: PCM checksum mismatch\n");
            ok = 0;
        }
    }
    free(ctx.workers);
#endif
    if (ok)
        ok = zvell_finish(ctx.writer);
    if (ok && ctx.trailing)
        fprintf(stderr, "Warning: %s trailing bytes after MD5-verified FLAC audio.\n",
                exact ? "preserved" : "ignored");
    if (reader)
        FLAC__stream_decoder_delete(reader);
    if (wav)
        fclose(wav);
    if (merged)
        fclose(merged);
    zvell_free(ctx.writer);
    free(ctx.pending);
    return ok;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int valid_picture(const zvell_info *info, uint64_t start, unsigned n)
{
    uint8_t value[4];
    unsigned pos = 4; /* Picture type. */
    if (n < 32)
        return 0;
    for (unsigned i = 0; i < 2; ++i) { /* MIME type and description */
        if (n - pos < 4 || !zvell_read_metadata(info, start + pos, value, 4))
            return 0;
        unsigned length = get_be32(value);
        pos += 4;
        if (length > n - pos)
            return 0;
        pos += length;
    }
    return n - pos >= 20 && zvell_read_metadata(info, start + pos + 16, value, 4) &&
           get_be32(value) == n - pos - 20;
}

typedef struct {
    FILE *file;
    const zvell_info *info;
    uint64_t before, after;
    int inserted, literal_comment;
} flac_output;

/* Let libFLAC write its vendor string. Reinsert the other blocks on
   either side of that comment, preserving their order and content. */
static int restore_metadata(flac_output *out, FLAC__StreamMetadata **blocks, unsigned *count)
{
    const zvell_info *info = out->info;
    unsigned seen = 0;
    for (uint64_t pos = 0; pos < info->metadata_size;) {
        unsigned type, n;
        if (++seen > MAX_BLOCKS || zvell_metadata_block(info, pos, &type, &n) != 1 ||
            (!keep_block(type) && type != ZVELL_LITERAL_APPLICATION) ||
            ((type == 2 || type == ZVELL_LITERAL_APPLICATION) && n < 4) ||
            (type == 6 && !valid_picture(info, pos + 4, n)))
            return 0;
        if (type == 4 || type == 5) {
            uint8_t *raw = malloc(n + 4);
            FLAC__StreamMetadata *block = raw && zvell_read_metadata(info, pos, raw, n + 4)
                ? FLAC__metadata_object_set_raw(raw, n + 4) : NULL;
            free(raw);
            if (!block)
                return 0;
            if (block->type != type || block->length != n || (type == 4 && (*count || out->literal_comment))) {
                FLAC__metadata_object_delete(block);
                return 0;
            }
            /* Keep the original vendor if libFLAC cannot serialize the new
               one and all fields together. Its writer also counts the header. */
            if (type == 4 && n - block->data.vorbis_comment.vendor_string.length +
                strlen(FLAC__VENDOR_STRING) > 0xfffffc) {
                out->literal_comment = 1;
                FLAC__metadata_object_delete(block);
            } else if (type == 4) {
                out->before = pos;
                out->after = pos + 4 + n;
                blocks[(*count)++] = block;
            } else {
                FLAC__metadata_object_delete(block);
            }
        }
        pos += 4 + n;
    }
    return 1;
}

static int write_blocks(flac_output *out, uint64_t pos, uint64_t end)
{
    while (pos < end) {
        uint8_t h[4];
        if (!zvell_read_metadata(out->info, pos, h, sizeof h))
            return 0;
        h[0] &= 127; /* The generated padding is always last. */
        if (h[0] == ZVELL_LITERAL_APPLICATION)
            h[0] = 2;
        unsigned n = get_be32(h) & 0xffffff;
        if (n + 4 > end - pos || fwrite(h, 1, 4, out->file) != 4 ||
            !flac_copy_metadata(out->file, out->info, pos + 4, n))
            return 0;
        pos += 4 + n;
    }
    return 1;
}

static FLAC__StreamEncoderWriteStatus write_flac(const FLAC__StreamEncoder *encoder,
        const FLAC__byte data[], size_t bytes, uint32_t samples, uint32_t frame, void *user)
{
    (void)encoder;
    (void)frame;
    flac_output *out = user;
    int comment = !out->inserted && !samples && bytes >= 4 && data[0] == 4;
    if (comment && (bytes != 4 + (get_be32(data) & 0xffffff) ||
                    !write_blocks(out, 0, out->before)))
        return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    if (!(comment && out->literal_comment) && fwrite(data, 1, bytes, out->file) != bytes)
        return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    if (comment) {
        if (!write_blocks(out, out->after, out->info->metadata_size))
            return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
        out->inserted = 1;
    }
    return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

static FLAC__StreamEncoderSeekStatus seek_flac(const FLAC__StreamEncoder *encoder,
                                              FLAC__uint64 offset, void *out)
{
    (void)encoder;
    if (offset > INT64_MAX || fseeko(((flac_output *)out)->file, (off_t)offset, SEEK_SET))
        return FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
    return FLAC__STREAM_ENCODER_SEEK_STATUS_OK;
}

static FLAC__StreamEncoderTellStatus tell_flac(const FLAC__StreamEncoder *encoder,
                                              FLAC__uint64 *offset, void *out)
{
    (void)encoder;
    off_t pos = ftello(((flac_output *)out)->file);
    if (pos < 0)
        return FLAC__STREAM_ENCODER_TELL_STATUS_ERROR;
    *offset = (FLAC__uint64)pos;
    return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}

/* Each run needs only the file offsets of its fragments. A chunk header
   can straddle two fragments. */
typedef struct {
    uint64_t part[MAX_BLOCKS], size;
} wave_run;

static int read_wave_run(const zvell_info *info, const wave_run *run, uint64_t pos,
                         uint8_t *data, size_t size)
{
    while (size) {
        size_t in = pos % WAVE_PART;
        size_t n = size > WAVE_PART - in ? WAVE_PART - in : size;
        if (!zvell_read_metadata(info, run->part[pos / WAVE_PART] + in, data, n))
            return 0;
        data += n;
        size -= n;
        pos += n;
    }
    return 1;
}

static int restore_wave_chunks(const zvell_info *info, wave_run runs[3], int *rf64, int *fact,
                               wave_source *source, unsigned app_type, int *imported)
{
    unsigned zone = 0, count = 0;
    for (uint64_t pos = 0; pos < info->metadata_size;) {
        unsigned type, n;
        if (++count > MAX_BLOCKS || zvell_metadata_block(info, pos, &type, &n) != 1)
            return 0;
        unsigned length = n + 4;
        pos += length;
        if (type == ZVELL_LITERAL_APPLICATION)
            *imported = 1;
        if (type != app_type || length < 8)
            continue;
        uint8_t p[50];
        if (!zvell_read_metadata(info, pos - length, p, length < sizeof p ? length : sizeof p))
            return 0;
        if (!memcmp(p + 4, "zvW2", 4)) {
            if (source->size || length <= 10 || length > 10 + sizeof source->fmt)
                return 0;
            source->flags = p[8];
            source->pad = p[9];
            source->size = length - 10;
            memcpy(source->fmt, p + 10, source->size);
            continue;
        }
        if (memcmp(p + 4, "zvW1", 4))
            continue;
        if (length < 9)
            return 0;
        if (p[8] == 3) {
            if (length != 9 || *rf64)
                return 0;
            *rf64 = 1;
            continue;
        }
        if (p[8] < zone || p[8] > 2 || length == 9)
            return 0;
        zone = p[8];
        wave_run *run = &runs[zone];
        if (run->size % WAVE_PART)
            return 0;
        run->part[run->size / WAVE_PART] = pos - length + 9;
        run->size += length - 9;
    }
    for (unsigned i = 0; i < 3; ++i) {
        const wave_run *run = &runs[i];
        uint64_t pos = 0;
        while (pos < run->size) {
            uint8_t h[8];
            if (run->size - pos < 8 || !read_wave_run(info, run, pos, h, sizeof h))
                return 0;
            pos += 8;
            uint64_t n = le(h + 4, 4);
            if (n + (n & 1) > run->size - pos || !memcmp(h, "fmt ", 4) ||
                !memcmp(h, "ds64", 4) || !memcmp(h, "data", 4))
                return 0;
            if (!memcmp(h, "fact", 4))
                *fact = 1;
            pos += n + (n & 1);
        }
    }
    return 1;
}

static int write_wave_run(FILE *out, const zvell_info *info, const wave_run *run)
{
    uint8_t buf[32768];
    for (uint64_t pos = 0; pos < run->size;) {
        size_t n = run->size - pos < sizeof buf ? (size_t)(run->size - pos) : sizeof buf;
        if (!read_wave_run(info, run, pos, buf, n) || fwrite(buf, 1, n, out) != n)
            return 0;
        pos += n;
    }
    return 1;
}

static int wave_layout(const zvell_info *info, int floating, uint32_t mask, wave_run runs[3],
                       int rf64, wave_source *source, unsigned *step)
{
    if (source->size) {
        conversion original = {0};
        uint32_t layout;
        if (!wave_format(&original, source->fmt, source->size, &layout) ||
            original.info.channels != info->channels || original.info.rate != info->rate ||
            original.info.bits != info->bits || original.floating != floating)
            return 0;
        *step = original.wav_bytes;
        /* An explicit edit to the channel mask takes precedence. */
        if (layout != mask)
            source->size = 0;
    }
    uint64_t bytes = info->frames * info->channels * (*step);
    unsigned flags = source->flags;
    if (flags > 7 || (!rf64 && flags) || (!(bytes & 1) && source->pad) ||
        ((flags & WAVE_PADDED_SIZE) && (!(bytes & 1) || (flags & WAVE_UNKNOWN_COUNT) ||
         source->pad || runs[2].size)) ||
        ((flags & WAVE_LITERAL_SIZE) && bytes + !!(flags & WAVE_PADDED_SIZE) >= UINT32_MAX))
        return 0;
    return 1;
}

static int write_wave(FILE *out, zvell_stream *reader, const zvell_info *info, int wave)
{
    unsigned step = (info->bits + 7) / 8;
    int floating = zvell_is_float(reader);
    uint32_t mask;
    if (!zvell_channel_mask(reader, &mask) || !wave_mask(mask, info->channels)) {
        fprintf(stderr, "WAV requires a complete speaker mask or zero.\n");
        return 0;
    }
    wave_run runs[3] = {0};
    int rf64 = 0, fact = 0, imported = 0;
    wave_source source = {0};
    if (info->format_version == ZVELL_FORMAT_VERSION &&
        (!restore_wave_chunks(info, runs, &rf64, &fact, &source, 2, &imported) ||
         !wave_layout(info, floating, mask, runs, rf64, &source, &step))) {
        fprintf(stderr, "Invalid stored WAV chunks.\n");
        return 0;
    }
    /* A FLAC export can carry our WAV layout back. Require a matching fmt
       and complete runs before treating any imported ID as a WAV record. */
    if (imported && !source.size && !rf64 && !runs[0].size && !runs[1].size && !runs[2].size &&
        (!restore_wave_chunks(info, runs, &rf64, &fact, &source, ZVELL_LITERAL_APPLICATION, &imported) ||
         !source.size || !wave_layout(info, floating, mask, runs, rf64, &source, &step))) {
        memset(runs, 0, sizeof runs);
        source = (wave_source){0};
        rf64 = fact = 0;
        step = (info->bits + 7) / 8;
    }
    unsigned align = step * info->channels;
    uint64_t bytes = info->frames * align;
    unsigned flags = source.flags;
    unsigned fmt = source.size ? source.size : 40;
    unsigned tail = floating && !fact && !source.size ? 20 : 8;
    uint64_t riff_size = 12 + fmt + tail + bytes + (bytes & 1) + runs[0].size + runs[1].size + runs[2].size;
    rf64 = rf64 || wave == WAVE_RF64 || riff_size > UINT32_MAX;
    uint8_t h[80] = {0};
    memcpy(h, rf64 ? "RF64" : "RIFF", 4);
    put_le(h + 4, rf64 ? UINT32_MAX : riff_size, 4);
    memcpy(h + 8, "WAVE", 4);
    if (fwrite(h, 1, 12, out) != 12)
        return 0;
    if (rf64) {
        uint8_t ds[36] = {0};
        memcpy(ds, "ds64", 4);
        put_le(ds + 4, 28, 4);
        put_le(ds + 8, riff_size + sizeof ds, 8);
        put_le(ds + 16, bytes + !!(flags & WAVE_PADDED_SIZE), 8);
        put_le(ds + 24, flags & WAVE_UNKNOWN_COUNT ? 0 : info->frames, 8);
        if (fwrite(ds, 1, sizeof ds, out) != sizeof ds)
            return 0;
    }
    memcpy(h + 12, "fmt ", 4);
    put_le(h + 16, fmt, 4);
    if (source.size)
        memcpy(h + 20, source.fmt, fmt);
    else {
        put_le(h + 20, 0xfffe, 2);
        put_le(h + 22, info->channels, 2);
        put_le(h + 24, info->rate, 4);
        put_le(h + 28, info->rate * align, 4);
        put_le(h + 32, align, 2);
        put_le(h + 34, 8 * step, 2);
        put_le(h + 36, 22, 2);
        put_le(h + 38, info->bits, 2);
        put_le(h + 40, mask, 4);
        put_le(h + 44, floating ? 3 : 1, 2);
        memcpy(h + 46, wave_guid_tail, 14);
    }
    if (tail == 20) {
        memcpy(h + 60, "fact", 4);
        put_le(h + 64, 4, 4);
        put_le(h + 68, info->frames > UINT32_MAX ? UINT32_MAX : info->frames, 4);
    }
    memcpy(h + 60 + tail - 8, "data", 4);
    put_le(h + 60 + tail - 4, rf64 && !(flags & WAVE_LITERAL_SIZE) ? UINT32_MAX :
           bytes + !!(flags & WAVE_PADDED_SIZE), 4);
    if (!write_wave_run(out, info, &runs[0]) || fwrite(h + 12, 1, fmt + 8, out) != fmt + 8 ||
        !write_wave_run(out, info, &runs[1]) || fwrite(h + 60, 1, tail, out) != tail)
        return 0;
    if (!runs[2].size)
        zvell_release_metadata(reader);
    uint8_t *pcm = malloc(info->channels * ZVELL_BLOCK * (step == 8 ? 8 : 4));
    if (!pcm)
        return 0;
    int n;
    while ((n = floating ? zvell_read_float(reader, pcm, ZVELL_BLOCK)
                         : zvell_read(reader, (int32_t *)pcm, ZVELL_BLOCK)) > 0) {
        unsigned samples = (unsigned)n * info->channels;
        /* Pack in place. Each output sample fits in the input just read. */
        for (unsigned i = 0; i < samples; ++i) {
            uint64_t v;
            if (step == 8)
                memcpy(&v, pcm + i * 8, 8);
            else {
                uint32_t word;
                memcpy(&word, pcm + i * 4, 4);
                v = word << (8 * step - info->bits);
                if (step == 1)
                    v ^= 128;
            }
            put_le(pcm + i * step, v, step);
        }
        if (fwrite(pcm, step, samples, out) != samples)
            break;
    }
    free(pcm);
    return n == 0 && (!(bytes & 1) || fputc(source.pad, out) != EOF) && write_wave_run(out, info, &runs[2]);
}

/* libFLAC's spaced-points helper increases the step after 32768 targets.
   Request each distinct frame explicitly, up to the 24-bit block limit. */
enum { FLAC_BLOCK = 4096 };

static int seek_targets(FLAC__StreamMetadata *table, const zvell_info *info)
{
    const unsigned limit = 0xffffff / FLAC__STREAM_METADATA_SEEKPOINT_LENGTH;
    uint64_t step = 10u * info->rate;
    uint64_t last = info->frames - 1;
    if (step < FLAC_BLOCK) {
        last -= last % step;
        step = FLAC_BLOCK;
    }
    step *= 1 + last / step / limit;
    unsigned count = (unsigned)(1 + last / step);
    if (!FLAC__metadata_object_seektable_resize_points(table, count))
        return 0;
    for (unsigned i = 0; i < count; ++i) {
        FLAC__StreamMetadata_SeekPoint point = {.sample_number = i * step};
        FLAC__metadata_object_seektable_set_point(table, i, point);
    }
    return 1;
}

static int decode(const char *path, FILE *out, int wave)
{
    FILE *in = fopen(path, "rb");
    if (!in)
        return 0;
    zvell_info info;
    zvell_stream *reader = zvell_decoder(in, &info);
    if (reader && wave) {
        int ok = write_wave(out, reader, &info, wave);
        zvell_free(reader);
        fclose(in);
        return ok;
    }
    if (reader && (zvell_is_float(reader) || info.channels > 8)) {
        fprintf(stderr, "FLAC requires integer PCM with up to 8 channels. Choose a .wav output.\n");
        zvell_free(reader);
        fclose(in);
        return 0;
    }
    if (reader && info.format_version == ZVELL_FORMAT_VERSION) {
        int exact = flac_restore_exact(out, reader, &info);
        if (exact >= 0) {
            if (!exact)
                fprintf(stderr, "Invalid exact FLAC data.\n");
            zvell_free(reader);
            fclose(in);
            return exact;
        }
    }
    FLAC__StreamEncoder *writer = FLAC__stream_encoder_new();
    flac_output dest = {.file = out, .info = &info};
    FILE *merged = NULL;
    FLAC__StreamMetadata *blocks[3];
    unsigned count = 0;
    int32_t *pcm = NULL;
    int ok = 0;
    if (!reader || !writer || !merge_comments(&info, &merged) || !restore_metadata(&dest, blocks, &count))
        goto done;

    /* Only the new FLAC encoder knows the byte offsets of its frames. */
    if (info.frames) {
        FLAC__StreamMetadata *table = FLAC__metadata_object_new(FLAC__METADATA_TYPE_SEEKTABLE);
        if (!table)
            goto done;
        blocks[count++] = table;
        if (!seek_targets(table, &info))
            goto done;
    }
    FLAC__StreamMetadata *padding = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PADDING);
    if (!padding)
        goto done;
    padding->length = 8192;
    blocks[count++] = padding;

    if (!FLAC__stream_encoder_set_channels(writer, info.channels) ||
        !FLAC__stream_encoder_set_bits_per_sample(writer, info.bits) ||
        !FLAC__stream_encoder_set_sample_rate(writer, info.rate) ||
        !FLAC__stream_encoder_set_streamable_subset(writer, false) ||
        !FLAC__stream_encoder_set_total_samples_estimate(writer, info.frames) ||
        !FLAC__stream_encoder_set_compression_level(writer, 5) ||
        !FLAC__stream_encoder_set_blocksize(writer, FLAC_BLOCK) ||
        !FLAC__stream_encoder_set_metadata(writer, blocks, count) ||
        FLAC__stream_encoder_init_stream(writer, write_flac, seek_flac, tell_flac, NULL, &dest)
            != FLAC__STREAM_ENCODER_INIT_STATUS_OK || !dest.inserted)
        goto done;

    pcm = malloc(info.channels * ZVELL_BLOCK * sizeof *pcm);
    if (!pcm)
        goto done;
    int n;
    while ((n = zvell_read(reader, pcm, ZVELL_BLOCK)) > 0) {
        if (!FLAC__stream_encoder_process_interleaved(writer, pcm, (unsigned)n))
            goto done;
    }
    ok = n == 0 && FLAC__stream_encoder_finish(writer);
done:
    free(pcm);
    if (writer)
        FLAC__stream_encoder_delete(writer);
    for (unsigned i = 0; i < count; ++i)
        FLAC__metadata_object_delete(blocks[i]);
    if (merged)
        fclose(merged);
    zvell_free(reader);
    fclose(in);
    return ok;
}

static void print_tag(void *user, const char *name, const char *value)
{
    fprintf(user, "%s=%s\n", name, value);
}

static void output_error(const char *path)
{
    if (errno == EEXIST)
        fprintf(stderr, "\"%s\" already exists. Choose a new output file.\n", path);
    else
        perror(path);
}

/* Keep the destination free until close succeeds. Another invocation may
   complete while this one is still converting or unwinding an error. */
static FILE *open_output(const char *path, char **temp)
{
    struct stat st;
    if (!lstat(path, &st)) {
        errno = EEXIST;
        output_error(path);
        return NULL;
    }
    if (errno != ENOENT) {
        output_error(path);
        return NULL;
    }
    const char *slash = strrchr(path, '/');
    size_t dir = slash ? (size_t)(slash + 1 - path) : 0;
    static const char pattern[] = ".zvell-XXXXXX";
    *temp = malloc(dir + sizeof pattern);
    if (!*temp)
        return NULL;
    memcpy(*temp, path, dir);
    memcpy(*temp + dir, pattern, sizeof pattern);
    int fd = mkstemp(*temp);
    FILE *out = fd < 0 ? NULL : fdopen(fd, "wb+");
    if (!out) {
        output_error(path);
        if (fd >= 0) {
            close(fd);
            unlink(*temp);
        }
        free(*temp);
    }
    return out;
}

static int close_output(FILE *out, char *temp, const char *path, int ok)
{
    struct stat file, named;
    int known = !fstat(fileno(out), &file);
    if (ferror(out) || fflush(out))
        ok = 0;
    if (ok) {
        /* mkstemp starts private. Publish with the usual output permissions. */
        mode_t mask = umask(077);
        umask(mask);
        if (fchmod(fileno(out), 0666 & ~mask)) {
            perror(path);
            ok = 0;
        }
    }
    if (fclose(out))
        ok = 0;
    if (!known || lstat(temp, &named) || named.st_dev != file.st_dev || named.st_ino != file.st_ino) {
        fprintf(stderr, "Temporary file for \"%s\" changed.\n", path);
        free(temp);
        return 0;
    }
    if (ok) {
#if defined(__linux__) && defined(RENAME_NOREPLACE) && (!defined(__ANDROID__) || __ANDROID_API__ >= 30)
        if (!renameat2(AT_FDCWD, temp, AT_FDCWD, path, RENAME_NOREPLACE)) {
            free(temp);
            return 1;
        }
        if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
            ok = 0;
        else
#endif
            ok = !link(temp, path);
        if (!ok)
            output_error(path);
    }
    if (unlink(temp))
        perror(temp);
    free(temp);
    return ok;
}

static int stdout_failed(void)
{
    return fflush(stdout) != 0 || ferror(stdout);
}

static int tag_command(char **argv, int list, const char *value)
{
    FILE *in = fopen(argv[2], "rb");
    if (!in) {
        perror(argv[2]);
        return 1;
    }
    int ok = 0;
    if (list) {
        zvell_info info;
        zvell_stream *reader = zvell_decoder(in, &info);
        ok = reader && zvell_tags(&info, print_tag, stdout) && !stdout_failed();
        zvell_free(reader);
    } else {
        char *temp;
        FILE *out = open_output(argv[3], &temp);
        if (!out) {
            fclose(in);
            return 1;
        }
        ok = zvell_set_tag(in, out, argv[4], value);
        ok = close_output(out, temp, argv[3], ok);
    }
    fclose(in);
    if (!ok)
        fprintf(stderr, "Could not %s tags in \"%s\".\n", list ? "read" : "edit", argv[2]);
    else if (!list)
        printf("Saved \"%s\" (%s %s)\n", argv[3], argv[4], value ? "set" : "cleared");
    return !ok;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        printf("zvell %s (ZVLG v%d)\nBuilt long before daylight\n",
               zvell_version(), ZVELL_FORMAT_VERSION);
        return stdout_failed();
    }
    int exact = 0;
    if (argc >= 5 && !strcmp(argv[1], "encode")) {
        for (int i = 2; i < argc - 2; ++i) {
            if (!strcmp(argv[i], "--exact")) {
                exact = 1;
                memmove(argv + i, argv + i + 1, (size_t)(argc - i) * sizeof *argv);
                --argc;
                break;
            }
        }
    }
#ifdef ZVELL_PARALLEL
    int jobs = omp_get_max_threads();
    /* Beyond five workers FLAC input typically limits a single track. */
    if (!getenv("OMP_NUM_THREADS") && jobs > 5)
        jobs = 5;
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "encode") &&
        (argc == 5 ? !strncmp(argv[2], "-j", 2) : !strcmp(argv[2], "-j"))) {
        const char *value = argc == 5 ? argv[2] + 2 : argv[3];
        char *end;
        errno = 0;
        long count = strtol(value, &end, 10);
        if (errno || *end || count < 1 || count > INT_MAX) {
            fprintf(stderr, "Expected a positive thread count after -j.\n");
            return 2;
        }
        jobs = (int)count;
        argv[2] = argv[argc - 2];
        argv[3] = argv[argc - 1];
        argc = 4;
    }
#endif
    if (argc != 4 || (strcmp(argv[1], "encode") && strcmp(argv[1], "decode"))) {
        if (argc == 3 && !strcmp(argv[1], "tags"))
            return tag_command(argv, 1, NULL);
        if (argc == 6 && !strcmp(argv[1], "tag"))
            return tag_command(argv, 0, argv[5]);
        if (argc == 5 && !strcmp(argv[1], "untag"))
            return tag_command(argv, 0, NULL);
        int help = argc == 2 && !strcmp(argv[1], "--help");
        fprintf(help ? stdout : stderr,
                "Usage  %s COMMAND [ARGS]\n"
#ifdef ZVELL_PARALLEL
                "  encode  [--exact] [-j N] input.flac|input.wav output.zvell\n"
#else
                "  encode  [--exact] input.flac|input.wav output.zvell\n"
#endif
                "  decode  input.zvell output.flac|output.wav\n"
                "  tags    input.zvell\n"
                "  tag     input.zvell output.zvell NAME VALUE\n"
                "  untag   input.zvell output.zvell NAME\n"
                "  --version\n"
                "FLAC: 1-8 channels, 4-32 bits. WAV/RF64: 1-12 channels, 4-32 bits or Float32/64.\n"
                "WAV preserves original bytes by default. Large files use RF64.\n"
                "Use --exact to preserve the original FLAC bytes. Decode detects it automatically.\n"
                "Output files must be new.\n", argv[0]);
        return help ? stdout_failed() : 2;
    }
    struct stat input, output;
    if (stat(argv[2], &input)) {
        perror(argv[2]);
        return 1;
    }
    char *temp;
    FILE *out = open_output(argv[3], &temp);
    if (!out)
        return 1;
    int ok;
    int encoding = !strcmp(argv[1], "encode");
    int wave = wave_path(argv[encoding ? 2 : 3]);
    if (encoding) {
#ifdef ZVELL_PARALLEL
        int available = omp_get_num_procs();
#pragma omp parallel num_threads(jobs < available ? jobs : available)
        {
#pragma omp single
            { ok = encode(argv[2], out, wave, exact); }
        }
#else
        ok = encode(argv[2], out, wave, exact);
#endif
    } else {
        ok = decode(argv[2], out, wave);
    }
    if (!close_output(out, temp, argv[3], ok)) {
        fprintf(stderr, "Could not %s \"%s\".\n", argv[1], argv[2]);
        return 1;
    }
    printf("%s \"%s\"", encoding ? "Encoded" : "Decoded", argv[3]);
    if (!stat(argv[3], &output) && input.st_size > 0) {
        double size = (double)output.st_size;
        if (size >= 1048576)
            printf(" (%.2f MiB", size / 1048576);
        else
            printf(" (%.0f bytes", size);
        printf(", %+.2f%%)", 100.0 * (size / input.st_size - 1.0));
    }
    putchar('\n');
    return 0;
}
