/* Reversible FLAC export for the CLI. RFC 9639 section 9.
   Retain the encoder decisions, never a second copy of the signal. */
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include "flac_exact.h"

#include <FLAC/stream_decoder.h>
#include <stdlib.h>
#include <string.h>

enum { PART = 0xffffff - 4, MAX_BLOCKS = ZVELL_MAX_BLOCKS };

static unsigned be24(const uint8_t *p)
{
    return ((unsigned)p[0] << 16) | ((unsigned)p[1] << 8) | p[2];
}

static void store24(uint8_t *p, unsigned n)
{
    p[0] = (uint8_t)(n >> 16);
    p[1] = (uint8_t)(n >> 8);
    p[2] = (uint8_t)n;
}

/* In capture mode, read FLAC and emit its control bits. In restore mode,
   read those bits and insert the signal derived from the decoded samples. */
typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    unsigned in, out, in_bits, out_bits;
    int capture, failed;
} bits;

static uint64_t take(bits *b, unsigned n)
{
    if (n > b->in_bits - b->in) {
        b->failed = 1;
        return 0;
    }
    uint64_t v = 0;
    while (n) {
        unsigned left = 8 - (b->in & 7);
        unsigned k = left < n ? left : n;
        v = (v << k) | ((b->src[b->in / 8] >> (left - k)) & ((1u << k) - 1));
        b->in += k;
        n -= k;
    }
    return v;
}

static void put(bits *b, unsigned n, uint64_t v)
{
    if (n > b->out_bits - b->out) {
        b->failed = 1;
        return;
    }
    while (n) {
        unsigned left = 8 - (b->out & 7);
        unsigned k = left < n ? left : n;
        n -= k;
        b->dst[b->out / 8] |= (uint8_t)(((v >> n) & ((1u << k) - 1)) << (left - k));
        b->out += k;
    }
}

static unsigned field(bits *b, unsigned n)
{
    unsigned v = (unsigned)take(b, n);
    put(b, n, v);
    return v;
}

static void signal_bits(bits *b, unsigned n, uint64_t value)
{
    if (b->capture) {
        if (take(b, n) != (value & ((UINT64_C(1) << n) - 1)))
            b->failed = 1;
    } else {
        put(b, n, value);
    }
}

static int64_t shift_down(int64_t v, unsigned n)
{
    return v >= 0 ? v >> n : -1 - ((-1 - v) >> n);
}

static int64_t sample(const int32_t *const pcm[], unsigned ch, unsigned mode, unsigned i)
{
    if (mode == 10 && !ch)
        return shift_down((int64_t)pcm[0][i] + pcm[1][i], 1);
    if (mode >= 8 && ch == (mode != 9))
        return (int64_t)pcm[0][i] - pcm[1][i];
    return pcm[ch][i];
}

static int subframe(bits *b, const int32_t *const pcm[], unsigned ch, unsigned mode,
                    unsigned n, unsigned depth)
{
    static const int fixed[5][4] = {
        {0}, {1}, {2, -1}, {3, -3, 1}, {4, -6, 4, -1}
    };
    if (mode >= 8 && ch == (mode != 9))
        ++depth;
    unsigned code = field(b, 7), wasted = 0;
    if (field(b, 1)) {
        do {
            if (++wasted >= depth)
                return 0;
        } while (!field(b, 1));
    }
    depth -= wasted;
    if (wasted || !code) {
        int64_t first = sample(pcm, ch, mode, 0);
        for (unsigned i = 0; i < n; ++i) {
            int64_t v = sample(pcm, ch, mode, i);
            if ((!code && v != first) || ((uint64_t)v & ((UINT64_C(1) << wasted) - 1)))
                return 0;
        }
    }
    if (code <= 1) {
        for (unsigned i = 0; i < (code ? n : 1); ++i)
            signal_bits(b, depth, (uint64_t)shift_down(sample(pcm, ch, mode, i), wasted));
        return !b->failed;
    }
    if ((code < 8 || code > 12) && (code < 32 || code > 63))
        return 0;
    unsigned order = code >= 32 ? code - 31 : code - 8;
    if (order >= n)
        return 0;
    int64_t history[32];
    for (unsigned i = 0; i < order; ++i) {
        history[i] = shift_down(sample(pcm, ch, mode, i), wasted);
        signal_bits(b, depth, (uint64_t)history[i]);
    }
    int coeff[32];
    unsigned shift = 0;
    if (code >= 32) {
        unsigned precision = field(b, 4) + 1;
        shift = field(b, 5);
        if (precision > 15 || shift > 15)
            return 0;
        int sign = 1 << (precision - 1);
        for (unsigned j = 0; j < order; ++j)
            coeff[j] = ((int)field(b, precision) ^ sign) - sign;
    } else {
        memcpy(coeff, fixed[order], order * sizeof *coeff);
    }
    unsigned method = field(b, 2);
    unsigned parts = 1u << field(b, 4);
    if (method > 1 || n % parts || n / parts <= order)
        return 0;
    unsigned i = order;
    for (unsigned p = 0; p < parts; ++p) {
        unsigned k = field(b, 4 + method);
        int escape = k == (1u << (4 + method)) - 1;
        if (escape)
            k = field(b, 5);
        for (; i < (p + 1) * (n / parts); ++i) {
            int64_t estimate = 0;
            for (unsigned j = 0; j < order; ++j)
                estimate += coeff[j] * history[(i - j - 1) & 31];
            int64_t v = shift_down(sample(pcm, ch, mode, i), wasted);
            history[i & 31] = v;
            int64_t residual = v - shift_down(estimate, shift);
            if (residual < -INT32_MAX || residual > INT32_MAX)
                return 0;
            if (escape) {
                if (k ? shift_down(residual, k - 1) != (residual < 0 ? -1 : 0) : residual != 0)
                    return 0;
                signal_bits(b, k, (uint64_t)residual);
            } else {
                uint32_t u = (uint32_t)(residual < 0 ? -2 * residual - 1 : 2 * residual);
                unsigned zeros = u >> k;
                if (b->capture) {
                    if (zeros > b->in_bits - b->in)
                        return 0;
                    while (zeros >= 32) {
                        if (take(b, 32))
                            return 0;
                        zeros -= 32;
                    }
                    if (take(b, zeros))
                        return 0;
                } else {
                    if (zeros > b->out_bits - b->out)
                        return 0;
                    b->out += zeros; /* The frame buffer starts zeroed. */
                }
                signal_bits(b, k + 1, (1u << k) | (u & ((1u << k) - 1)));
            }
            if (b->failed)
                return 0;
        }
    }
    return !b->failed;
}

/* Keep the original variable-length frame/sample number, optional fields,
   header CRC and frame CRC. The only omitted padding bits must be zero. */
static int frame(bits *b, const zvell_info *info, const int32_t *const pcm[], unsigned n)
{
    if ((field(b, 16) & 0xfffe) != 0xfff8)
        return 0;
    unsigned block = field(b, 4);
    unsigned rate = field(b, 4);
    unsigned mode = field(b, 4);
    if (!block || rate == 15 || mode > 10 || (mode < 8 ? mode + 1 : 2) != info->channels ||
        (field(b, 4) & 1))
        return 0;
    unsigned first = field(b, 8);
    if (first >= 128) {
        if (first < 192 || first == 255)
            return 0;
        for (unsigned flag = 64; first & flag; flag >>= 1)
            if ((field(b, 8) & 0xc0) != 0x80)
                return 0;
    }
    unsigned count = block == 1 ? 192 : block <= 5 ? 576u << (block - 2) :
        block <= 7 ? field(b, (block - 5) * 8) + 1 : 256u << (block - 8);
    if (count != n)
        return 0;
    if (rate >= 12)
        field(b, rate == 12 ? 8 : 16);
    field(b, 8);
    for (unsigned c = 0; c < info->channels; ++c)
        if (!subframe(b, pcm, c, mode, n, info->bits))
            return 0;
    signal_bits(b, (0u - (b->capture ? b->in : b->out)) & 7, 0);
    field(b, 16);
    return !b->failed && (b->capture ? b->in == b->in_bits : b->out == b->out_bits);
}

typedef struct {
    uint8_t *data;
    unsigned capacity, limit;
} buffer;

static uint8_t *reserve(buffer *buf, unsigned size)
{
    if (size > buf->limit)
        return NULL;
    if (size > buf->capacity) {
        unsigned cap = size + size / 2 + 4096;
        if (cap > buf->limit)
            cap = buf->limit;
        uint8_t *data = realloc(buf->data, cap);
        if (!data)
            return NULL;
        buf->data = data;
        buf->capacity = cap;
    }
    return buf->data;
}

typedef struct {
    const zvell_info *info;
    FILE *source;
    buffer record, raw;
    uint64_t offset, samples;
    unsigned blocks, used;
    int failed, has_md5;
} capture;

/* Full fragments have a known length. Patch just the last one at EOF. */
static int recipe_write(capture *s, const uint8_t *p, unsigned n)
{
    FILE *out = s->info->metadata_file;
    while (n) {
        if (!s->used || s->used == PART) {
            static const uint8_t h[8] = {0x82, 255, 255, 255, 'z', 'v', 'F', '1'};
            if (++s->blocks > MAX_BLOCKS || fwrite(h, 1, sizeof h, out) != sizeof h)
                return 0;
            s->used = 0;
        }
        unsigned k = n < PART - s->used ? n : PART - s->used;
        if (fwrite(p, 1, k, out) != k)
            return 0;
        s->used += k;
        p += k;
        n -= k;
    }
    return 1;
}

static int capture_bytes(capture *s, uint64_t n)
{
    uint8_t buf[32768];
    while (n) {
        unsigned k = n < sizeof buf ? (unsigned)n : sizeof buf;
        if (fread(buf, 1, k, s->source) != k || !recipe_write(s, buf, k))
            return 0;
        n -= k;
    }
    return 1;
}

/* Keep headers, STREAMINFO and SEEKTABLE. Compare other bodies against
   the staged blocks before referencing them. PADDING must be all zero. */
static int capture_metadata(capture *s)
{
    uint64_t regular = 0;
    uint8_t p[34];
    if (fread(p, 1, 4, s->source) != 4 || memcmp(p, "fLaC", 4) || !recipe_write(s, p, 4))
        return 0;
    for (unsigned index = 0; index < MAX_BLOCKS; ++index) {
        if (fread(p, 1, 4, s->source) != 4 || !recipe_write(s, p, 4))
            return 0;
        unsigned n = be24(p + 1), type = p[0] & 127, last = p[0] & 128;
        if ((!index) != (!type) || (!type && n != 34))
            return 0;
        s->offset += n + 4;
        if (!type) {
            if (fread(p, 1, n, s->source) != n || !recipe_write(s, p, n))
                return 0;
            s->has_md5 = memcmp(p + 18, (uint8_t[16]){0}, 16) != 0;
        } else if (type == 3) {
            if (!capture_bytes(s, n))
                return 0;
        } else {
            unsigned kind, size;
            if (type != 1 && (zvell_metadata_block(s->info, regular, &kind, &size) != 1 ||
                              (kind != type && !(type == 2 && kind == ZVELL_LITERAL_APPLICATION)) || size != n))
                return 0;
            uint8_t block[16384], other[16384] = {0};
            for (unsigned pos = 0; pos < n;) {
                unsigned k = n - pos < sizeof block ? n - pos : sizeof block;
                if (fread(block, 1, k, s->source) != k ||
                    (type != 1 && !zvell_read_metadata(s->info, regular + 4 + pos, other, k)) ||
                    memcmp(block, other, k))
                    return 0;
                pos += k;
            }
            if (type != 1)
                regular += n + 4;
        }
        if (last)
            return regular == s->info->metadata_size;
    }
    return 0;
}

static FLAC__StreamDecoderWriteStatus capture_frame(const FLAC__StreamDecoder *decoder,
        const FLAC__Frame *f, const int32_t *const pcm[], void *user)
{
    capture *s = user;
    FLAC__uint64 end;
    unsigned n = f->header.blocksize;
    if (s->failed || !n || n > 65535 ||
        (s->info->frames && s->samples + n > s->info->frames) ||
        f->header.channels != s->info->channels ||
        f->header.bits_per_sample != s->info->bits || f->header.sample_rate != s->info->rate ||
        !FLAC__stream_decoder_get_decode_position(decoder, &end) || end <= s->offset ||
        end - s->offset > 0xffffff)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    unsigned size = (unsigned)(end - s->offset);
    uint8_t *raw = reserve(&s->raw, size);
    uint8_t *p = reserve(&s->record, size + 5);
    if (!raw || !p || fread(raw, 1, size, s->source) != size)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    store24(p, size);
    p[3] = (uint8_t)(n >> 8);
    p[4] = (uint8_t)n;
    memset(p + 5, 0, size);
    bits b = {.src = raw, .dst = p + 5, .in_bits = size * 8,
              .out_bits = size * 8, .capture = 1};
    if (!frame(&b, s->info, pcm, n) || !recipe_write(s, p, 5 + (b.out + 7) / 8))
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    s->offset = end;
    s->samples += n;
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void capture_error(const FLAC__StreamDecoder *decoder, FLAC__StreamDecoderErrorStatus status,
                          void *user)
{
    (void)decoder;
    capture *s = user;
    if (status != FLAC__STREAM_DECODER_ERROR_STATUS_LOST_SYNC ||
        !s->samples || s->samples != s->info->frames)
        s->failed = 1;
}

/* Some files have a trailer after the last complete frame. Accept it only
   after libFLAC has verified the declared length and nonzero PCM digest. */
static int capture_trailer(capture *s)
{
    if (fseeko(s->source, 0, SEEK_END))
        return 0;
    off_t end = ftello(s->source);
    if (end < 0 || (uint64_t)end < s->offset)
        return 0;
    uint64_t n = (uint64_t)end - s->offset;
    if (!n)
        return 1;
    if (!s->samples || s->samples != s->info->frames || !s->has_md5 ||
        n > ZVELL_MAX_METADATA || fseeko(s->source, (off_t)s->offset, SEEK_SET))
        return 0;
    /* Zero is reserved for an extended trailer length. */
    uint8_t h[12] = {0};
    unsigned bytes = n > UINT32_MAX ? 12 : 4;
    for (unsigned i = 0; i < (bytes == 12 ? 8u : 4u); ++i)
        h[bytes - i - 1] = (uint8_t)(n >> (8 * i));
    return recipe_write(s, h, bytes) && capture_bytes(s, n);
}

int flac_capture_exact(const char *path, zvell_info *info, unsigned blocks)
{
    capture s = {.info = info, .source = fopen(path, "rb"), .offset = 4, .blocks = blocks,
                 .record.limit = 0xffffff + 5, .raw.limit = 0xffffff};
    FLAC__StreamDecoder *reader = FLAC__stream_decoder_new();
    int ok = 0;
    if (!s.source || !reader || !capture_metadata(&s) ||
        !FLAC__stream_decoder_set_md5_checking(reader, true) ||
        FLAC__stream_decoder_init_file(reader, path, capture_frame, NULL, capture_error, &s)
            != FLAC__STREAM_DECODER_INIT_STATUS_OK ||
        !FLAC__stream_decoder_process_until_end_of_stream(reader) || s.failed ||
        !FLAC__stream_decoder_finish(reader) || (info->frames && info->frames != s.samples) ||
        !capture_trailer(&s))
        goto done;
    FILE *out = info->metadata_file;
    off_t end = ftello(out);
    uint8_t length[3];
    store24(length, s.used + 4);
    if (end < ZVELL_HEADER_SIZE + s.used + 8 || fseeko(out, end - s.used - 7, SEEK_SET) ||
        fwrite(length, 1, 3, out) != 3 || fseeko(out, end, SEEK_SET))
        goto done;
    info->metadata_size = (uint64_t)end - ZVELL_HEADER_SIZE;
    info->frames = s.samples;
    ok = 1;
done:
    if (reader)
        FLAC__stream_decoder_delete(reader);
    if (s.source)
        fclose(s.source);
    free(s.record.data);
    free(s.raw.data);
    return ok;
}

/* A short read window covers many frame records. Only a single unusually
   large frame can grow it. Fragment headers never enter the bit reader. */
typedef struct {
    const zvell_info *info;
    uint64_t start, length, pos, base;
    unsigned valid;
    buffer window;
} recipe;

static const uint8_t *peek(recipe *r, unsigned n)
{
    uint64_t left = r->length - r->pos;
    if (!n || n > left)
        return NULL;
    if (r->pos - r->base + n <= r->valid)
        return r->window.data + (size_t)(r->pos - r->base);
    unsigned need = n < 32768 ? 32768 : n;
    if (need > left)
        need = (unsigned)left;
    if (!reserve(&r->window, need))
        return NULL;
    r->base = r->pos;
    r->valid = left < r->window.capacity ? (unsigned)left : r->window.capacity;
    for (unsigned i = 0; i < r->valid;) {
        uint64_t pos = r->base + i;
        unsigned k = PART - (unsigned)(pos % PART);
        if (k > r->valid - i)
            k = r->valid - i;
        uint64_t offset = r->start + pos + 8 * (1 + pos / PART);
        if (!zvell_read_metadata(r->info, offset, r->window.data + i, k))
            return NULL;
        i += k;
    }
    return r->window.data;
}

static int copy_recipe(FILE *out, recipe *r, uint64_t size)
{
    while (size) {
        unsigned n = size > 32768 ? 32768 : (unsigned)size;
        const uint8_t *p = peek(r, n);
        if (!p || fwrite(p, 1, n, out) != n)
            return 0;
        r->pos += n;
        size -= n;
    }
    return 1;
}

int flac_copy_metadata(FILE *out, const zvell_info *info, uint64_t pos, unsigned n)
{
    uint8_t buf[32768];
    while (n) {
        unsigned k = n < sizeof buf ? n : sizeof buf;
        if (!zvell_read_metadata(info, pos, buf, k) || fwrite(buf, 1, k, out) != k)
            return 0;
        pos += k;
        n -= k;
    }
    return 1;
}

static int restore_metadata(FILE *out, recipe *r, uint64_t added)
{
    static const uint8_t zeros[4096] = {0};
    const zvell_info *info = r->info;
    const uint8_t *p = peek(r, 4);
    if (!p || memcmp(p, "fLaC", 4) || fwrite(p, 1, 4, out) != 4)
        return 0;
    r->pos += 4;
    uint64_t regular = 0;
    int comments = 0;
    for (unsigned index = 0; index < MAX_BLOCKS; ++index) {
        p = peek(r, 4);
        if (!p)
            return 0;
        uint8_t h[4];
        memcpy(h, p, 4);
        r->pos += 4;
        unsigned n = be24(h + 1), type = h[0] & 127, last = h[0] & 128;
        if ((!index) != (!type) || (!type && n != 34))
            return 0;
        if (!type) {
            const uint8_t *body = peek(r, n);
            if (!body)
                return 0;
            uint64_t format = 0;
            for (unsigned i = 10; i < 18; ++i)
                format = (format << 8) | body[i];
            uint64_t samples = format & ((UINT64_C(1) << 36) - 1);
            if (format >> 44 != info->rate || ((format >> 41) & 7) + 1 != info->channels ||
                ((format >> 36) & 31) + 1 != info->bits || (samples && samples != info->frames))
                return 0;
        } else if (type != 1 && type != 3) {
            unsigned kind, actual;
            if ((type != 2 && type != 4 && type != 5 && type != 6) ||
                regular >= r->start || zvell_metadata_block(info, regular, &kind, &actual) != 1 ||
                (kind != type && !(type == 2 && kind == ZVELL_LITERAL_APPLICATION)) || (actual != n && type != 4))
                return 0;
            if (type == 4)
                ++comments;
            n = actual;
            store24(h + 1, n);
        }
        if (last && added)
            h[0] &= 127;
        if (fwrite(h, 1, 4, out) != 4)
            return 0;
        if (!type || type == 3) {
            if (!copy_recipe(out, r, n))
                return 0;
        } else if (type == 1) {
            while (n) {
                unsigned k = n < sizeof zeros ? n : sizeof zeros;
                if (fwrite(zeros, 1, k, out) != k)
                    return 0;
                n -= k;
            }
        } else {
            if (!flac_copy_metadata(out, info, regular + 4, n))
                return 0;
            regular += 4 + n;
        }
        if (last) {
            if (added && (comments ||
                !flac_copy_metadata(out, info, added, (unsigned)(info->metadata_size - added))))
                return 0;
            return regular == r->start;
        }
    }
    return 0;
}

/* ZVELL blocks and FLAC frames have independent boundaries. Retain the
   unread tail of the current ZVELL block for the following FLAC frame. */
static int restore_frames(FILE *out, zvell_stream *reader, const zvell_info *info,
                          recipe *r)
{
    unsigned channels = info->channels;
    int32_t *pcm = malloc(channels * ZVELL_BLOCK * sizeof *pcm);
    buffer raw = {.limit = 0xffffff}, planar = {.limit = 65535 * 8 * sizeof(int32_t)};
    uint64_t remaining = info->frames;
    unsigned at = 0, have = 0;
    int ok = 0;
    if (!pcm)
        goto done;
    /* Check the original FLAC CRC-16 against the reconstructed frame. */
    uint16_t table[256];
    for (unsigned i = 0; i < 256; ++i) {
        unsigned v = i << 8;
        for (unsigned j = 0; j < 8; ++j)
            v = (v << 1) ^ ((v & 0x8000) ? 0x8005 : 0);
        table[i] = (uint16_t)v;
    }
    while (remaining) {
        const uint8_t *p = peek(r, 5);
        if (!p)
            goto done;
        unsigned size = be24(p), n = ((unsigned)p[3] << 8) | p[4];
        r->pos += 5;
        if (!n || n > remaining || size < 8)
            goto done;
        uint8_t *bytes = reserve(&raw, size);
        int32_t *samples = (int32_t *)reserve(&planar, n * channels * sizeof(int32_t));
        if (!bytes || !samples)
            goto done;
        const int32_t *planes[8];
        for (unsigned c = 0; c < channels; ++c)
            planes[c] = samples + c * n;
        for (unsigned i = 0; i < n; ++i) {
            if (at == have) {
                int count = zvell_read(reader, pcm, ZVELL_BLOCK);
                if (count <= 0)
                    goto done;
                at = 0;
                have = (unsigned)count;
            }
            for (unsigned c = 0; c < channels; ++c)
                samples[c * n + i] = pcm[at * channels + c];
            ++at;
        }
        memset(bytes, 0, size);
        uint64_t left = r->length - r->pos;
        unsigned available = left < size ? (unsigned)left : size;
        p = peek(r, available);
        if (!p)
            goto done;
        bits b = {.src = p, .dst = bytes, .in_bits = available * 8,
                  .out_bits = size * 8};
        if (!frame(&b, info, planes, n) || take(&b, (0u - b.in) & 7) || b.failed)
            goto done;
        uint16_t crc = 0;
        for (unsigned i = 0; i < size; ++i)
            crc = (uint16_t)((crc << 8) ^ table[(crc >> 8) ^ bytes[i]]);
        if (crc || fwrite(bytes, 1, size, out) != size)
            goto done;
        r->pos += b.in / 8;
        remaining -= n;
    }
    if (r->pos < r->length) {
        const uint8_t *p = peek(r, 4);
        if (!p)
            goto done;
        uint64_t size = ((unsigned)p[0] << 24) | be24(p + 1);
        r->pos += 4;
        if (!size) {
            p = peek(r, 8);
            if (!p)
                goto done;
            for (unsigned i = 0; i < 8; ++i)
                size = (size << 8) | p[i];
            if (size <= UINT32_MAX)
                goto done;
            r->pos += 8;
        }
        if (size != r->length - r->pos || !copy_recipe(out, r, size))
            goto done;
    }
    ok = at == have && zvell_read(reader, pcm, ZVELL_BLOCK) == 0;
done:
    free(pcm);
    free(planar.data);
    free(raw.data);
    return ok;
}

int flac_restore_exact(FILE *out, zvell_stream *reader, const zvell_info *info)
{
    recipe r = {.info = info, .window.limit = 0xffffff};
    uint64_t added = 0;
    unsigned count = 0;
    for (uint64_t pos = 0; pos < info->metadata_size;) {
        unsigned type, n;
        uint8_t id[4];
        if (++count > MAX_BLOCKS || zvell_metadata_block(info, pos, &type, &n) != 1)
            return 0;
        if (type == 2 && n >= 4 && !zvell_read_metadata(info, pos + 4, id, 4))
            return 0;
        if (type == 2 && n >= 4 && !memcmp(id, "zvF1", 4)) {
            if (n == 4 || added || r.length % PART)
                return 0;
            if (!r.length)
                r.start = pos;
            r.length += n - 4;
        } else if (r.length) {
            /* Adding the first Vorbis comment appends it to ZVELL metadata. */
            if (added || type != 4)
                return 0;
            added = pos;
        }
        pos += 4 + n;
    }
    if (!r.length)
        return -1;
    int result = restore_metadata(out, &r, added) && restore_frames(out, reader, info, &r);
    free(r.window.data);
    return result;
}
