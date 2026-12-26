#include "zvell.h"

#include <FLAC/metadata.h>
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef ZVELL_PARALLEL
#ifndef _OPENMP
#error "ZVELL_PARALLEL requires OpenMP with taskwait depend"
#endif
#include <omp.h>
#include <md5.h>
#endif

enum { MAX_BLOCKS = 1024 };

#ifdef ZVELL_PARALLEL
typedef struct {
    int32_t work[5][ZVELL_BLOCK];
} workspace;

typedef struct {
    int32_t pcm[2][ZVELL_BLOCK];
    uint8_t raw[6 * ZVELL_BLOCK];
    unsigned bytes;
} slot;
#endif

typedef struct {
    zvell_stream *writer;
    zvell_info info;
    uint8_t *metadata;
    uint64_t frames;
#ifdef ZVELL_PARALLEL
    slot *ring;
    workspace *workers;
    unsigned next, slots;
    uint64_t submitted;
    int write_failed;
    MD5_CTX md5;
    uint8_t expected[16];
#endif
    int32_t pending[2][ZVELL_BLOCK];
    unsigned filled;
    unsigned blocks;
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

/* Ask libFLAC to serialize just the picture descriptor. The image is
   already present in the callback and can go straight to its destination. */
static int copy_block(uint8_t *dst, const FLAC__StreamMetadata *block)
{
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
    memcpy(dst, raw, header.length + 4);
    free(raw);
    if (image) {
        put_be32(dst + header.length, image);
        memcpy(dst + header.length + 4, block->data.picture.data, image);
    }
    /* Each block can be parsed independently by libFLAC. */
    put_be32(dst, ((0x80u | block->type) << 24) | block->length);
    return 1;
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
    uint8_t *data = realloc(ctx->metadata, ctx->info.metadata_size + length);
    if (!data) {
        ctx->failed = 1;
        return;
    }
    ctx->metadata = data;
    if (!copy_block(data + ctx->info.metadata_size, block)) {
        ctx->failed = 1;
        return;
    }
    ctx->info.metadata_size += length;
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
static void interleave_pcm(slot *job, unsigned n, unsigned bits)
{
    uint8_t *raw = job->raw;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t l = (uint32_t)job->pcm[0][i], r = (uint32_t)job->pcm[1][i];
        *raw++ = (uint8_t)l;
        *raw++ = (uint8_t)(l >> 8);
        if (bits == 24)
            *raw++ = (uint8_t)(l >> 16);
        *raw++ = (uint8_t)r;
        *raw++ = (uint8_t)(r >> 8);
        if (bits == 24)
            *raw++ = (uint8_t)(r >> 16);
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
        unsigned bits = ctx->info.bits;
#pragma omp task firstprivate(job, ctx, bits, position, n) depend(out: job[0])
        {
            /* No scheduling point until the packet is copied. Each thread
               reuses one scratch buffer across independent queue entries. */
            int32_t (*work)[ZVELL_BLOCK] = ctx->workers[omp_get_thread_num()].work;
            job->bytes = zvell_packet(work, bits, position, job->pcm[0], job->pcm[1], n);
            if (ctx->has_md5)
                interleave_pcm(job, n, bits);
            memcpy(job->pcm, work + 3, job->bytes);
        }
        /* The stream dependency serializes both the digest and the file. */
#pragma omp task firstprivate(job, ctx, n, bits) depend(inout: job[0], ctx->write_failed)
        {
            if (!ctx->write_failed) {
                if (ctx->has_md5)
                    MD5Update(&ctx->md5, job->raw, 2 * n * (bits / 8));
                if (!zvell_append(ctx->writer, job->pcm, job->bytes, n))
                    ctx->write_failed = 1;
            }
        }
        return 1;
    }
#endif
    return zvell_write(ctx->writer, ctx->pending[0], ctx->pending[1], n);
}

static FLAC__StreamDecoderWriteStatus on_pcm(const FLAC__StreamDecoder *decoder,
        const FLAC__Frame *frame, const FLAC__int32 *const samples[], void *user)
{
    (void)decoder;
    conversion *ctx = user;
    const FLAC__FrameHeader *h = &frame->header;
    if (ctx->failed || ctx->trailing || h->channels != 2 || h->sample_rate != ctx->info.rate ||
        h->bits_per_sample != ctx->info.bits)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    for (unsigned i = 0; i < h->blocksize;) {
        unsigned n = h->blocksize - i;
        if (n > ZVELL_BLOCK - ctx->filled)
            n = ZVELL_BLOCK - ctx->filled;
        int32_t (*pcm)[ZVELL_BLOCK] = ctx->pending;
#ifdef ZVELL_PARALLEL
        if (ctx->ring) {
            slot *job = ctx->ring + ctx->next;
            if (!ctx->filled) {
#pragma omp taskwait depend(in: job[0])
            }
            pcm = job->pcm;
        }
#endif
        for (unsigned ch = 0; ch < 2; ++ch)
            memcpy(pcm[ch] + ctx->filled, samples[ch] + i, n * sizeof(int32_t));
        ctx->filled += n;
        i += n;
        if (ctx->filled == ZVELL_BLOCK && !submit(ctx))
            return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }
    ctx->frames += h->blocksize;
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static int encode(const char *path, FILE *out)
{
    FLAC__StreamDecoder *reader = FLAC__stream_decoder_new();
    if (!reader)
        return 0;
    conversion ctx = {0};
    int ok = 0;
    bool library_md5 = true;
#ifdef ZVELL_PARALLEL
    unsigned threads = (unsigned)omp_get_num_threads();
    if (threads > 1) {
        ctx.slots = 2 * threads + (threads < 4 ? 2 * threads : 8);
        ctx.workers = malloc(threads * sizeof(workspace));
        if (ctx.workers)
            ctx.ring = malloc(ctx.slots * sizeof(slot));
    }
    if (ctx.ring) {
        MD5Init(&ctx.md5);
        library_md5 = false;
    }
#endif
    if (!FLAC__stream_decoder_set_md5_checking(reader, library_md5) ||
        !FLAC__stream_decoder_set_metadata_respond_all(reader) ||
        FLAC__stream_decoder_init_file(reader, path, on_pcm, on_metadata, on_error, &ctx)
            != FLAC__STREAM_DECODER_INIT_STATUS_OK ||
        !FLAC__stream_decoder_process_until_end_of_metadata(reader) || ctx.failed)
        goto done;
    if (ctx.info.channels != 2 || (ctx.info.bits != 16 && ctx.info.bits != 24)) {
        fprintf(stderr, "Expected stereo FLAC with 16 or 24 bits per sample.\n");
        goto done;
    }
    ctx.info.metadata = ctx.metadata;
    ctx.writer = zvell_encoder(out, &ctx.info);
    free(ctx.metadata);
    ctx.metadata = NULL;
    ok = ctx.writer && FLAC__stream_decoder_process_until_end_of_stream(reader) &&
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
        fprintf(stderr, "Warning: ignored trailing bytes after MD5-verified FLAC audio.\n");
    FLAC__stream_decoder_delete(reader);
    zvell_free(ctx.writer);
    free(ctx.metadata);
    return ok;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Parse only the descriptor. The stream encoder borrows the image from
   the ZVELL reader until the FLAC writer is destroyed. */
static FLAC__StreamMetadata *restore_picture(const uint8_t *p, unsigned length)
{
    unsigned pos = 8; /* Block header and picture type. */
    if (length < 36)
        return NULL;
    for (unsigned i = 0; i < 2; ++i) { /* MIME type and description */
        if (length - pos < 4)
            return NULL;
        uint32_t size = get_be32(p + pos);
        pos += 4;
        if (size > length - pos)
            return NULL;
        pos += size;
    }
    if (length - pos < 20)
        return NULL;
    pos += 20; /* Dimensions, depth, palette size and image length. */
    unsigned image = length - pos;
    if (get_be32(p + pos - 4) != image)
        return NULL;
    uint8_t *header = malloc(pos);
    if (!header)
        return NULL;
    memcpy(header, p, pos);
    put_be32(header, ((uint32_t)p[0] << 24) | (pos - 4));
    put_be32(header + pos - 4, 0);
    FLAC__StreamMetadata *block = FLAC__metadata_object_set_raw(header, pos);
    free(header);
    if (block && image) {
        FLAC__StreamMetadata_Picture *picture = &block->data.picture;
        if (picture->data || picture->data_length) {
            FLAC__metadata_object_delete(block);
            return NULL;
        }
        picture->data = (uint8_t *)p + pos;
        picture->data_length = image;
        block->length += image;
    }
    return block;
}

static int restore_metadata(zvell_stream *reader, const zvell_info *info,
                            FLAC__StreamMetadata **blocks, unsigned *count)
{
    const uint8_t *p = info->metadata;
    unsigned remaining = info->metadata_size;
    bool borrowed = false;
    while (remaining) {
        if (remaining < 4 || *count >= MAX_BLOCKS || !(p[0] & 0x80) || !keep_block(p[0] & 127))
            return 0;
        unsigned length = 4u + (get_be32(p) & 0xffffff);
        if (length > remaining)
            return 0;
        FLAC__StreamMetadata *block = (p[0] & 127) == FLAC__METADATA_TYPE_PICTURE
            ? restore_picture(p, length) : FLAC__metadata_object_set_raw((uint8_t *)p, length);
        if (!block)
            return 0;
        blocks[(*count)++] = block;
        if (block->type != (p[0] & 127) || block->length + 4 != length)
            return 0;
        if (block->type == FLAC__METADATA_TYPE_PICTURE && block->data.picture.data_length)
            borrowed = true;
        p += length;
        remaining -= length;
    }
    if (!borrowed)
        zvell_release_metadata(reader);
    return 1;
}

/* Keep ownership of the output stream to check both flush and close errors. */
static FLAC__StreamEncoderWriteStatus write_flac(const FLAC__StreamEncoder *encoder,
        const FLAC__byte data[], size_t bytes, uint32_t samples, uint32_t frame, void *out)
{
    (void)encoder;
    (void)samples;
    (void)frame;
    return fwrite(data, 1, bytes, out) == bytes ? FLAC__STREAM_ENCODER_WRITE_STATUS_OK
                                              : FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
}

static FLAC__StreamEncoderSeekStatus seek_flac(const FLAC__StreamEncoder *encoder,
                                              FLAC__uint64 offset, void *out)
{
    (void)encoder;
    if (offset > LONG_MAX || fseek(out, (long)offset, SEEK_SET))
        return FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
    return FLAC__STREAM_ENCODER_SEEK_STATUS_OK;
}

static FLAC__StreamEncoderTellStatus tell_flac(const FLAC__StreamEncoder *encoder,
                                              FLAC__uint64 *offset, void *out)
{
    (void)encoder;
    long pos = ftell(out);
    if (pos < 0)
        return FLAC__STREAM_ENCODER_TELL_STATUS_ERROR;
    *offset = (FLAC__uint64)pos;
    return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}

static int decode(const char *path, FILE *out)
{
    FILE *in = fopen(path, "rb");
    if (!in)
        return 0;
    zvell_info info;
    zvell_stream *reader = zvell_decoder(in, &info);
    FLAC__StreamEncoder *writer = FLAC__stream_encoder_new();
    FLAC__StreamMetadata *blocks[MAX_BLOCKS + 2];
    unsigned count = 0;
    int ok = 0;
    if (!reader || !writer || !restore_metadata(reader, &info, blocks, &count))
        goto done;

    /* Only the new FLAC encoder knows the byte offsets of its frames. */
    if (info.frames) {
        FLAC__StreamMetadata *table = FLAC__metadata_object_new(FLAC__METADATA_TYPE_SEEKTABLE);
        if (!table)
            goto done;
        blocks[count++] = table;
        if (!FLAC__metadata_object_seektable_template_append_spaced_points_by_samples(
                table, 10u * info.rate, info.frames))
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
        !FLAC__stream_encoder_set_metadata(writer, blocks, count) ||
        FLAC__stream_encoder_init_stream(writer, write_flac, seek_flac, tell_flac, NULL, out)
            != FLAC__STREAM_ENCODER_INIT_STATUS_OK)
        goto done;

    int32_t pcm[ZVELL_BLOCK * 2];
    int n;
    while ((n = zvell_read(reader, pcm, ZVELL_BLOCK)) > 0) {
        if (!FLAC__stream_encoder_process_interleaved(writer, pcm, (unsigned)n))
            goto done;
    }
    ok = n == 0 && FLAC__stream_encoder_finish(writer);
done:
    if (writer)
        FLAC__stream_encoder_delete(writer);
    for (unsigned i = 0; i < count; ++i) {
        FLAC__StreamMetadata *block = blocks[i];
        if (block->type == FLAC__METADATA_TYPE_PICTURE && block->data.picture.data_length) {
            /* Detach the borrowed bytes before freeing the descriptor. */
            block->length -= block->data.picture.data_length;
            block->data.picture.data_length = 0;
            block->data.picture.data = NULL;
        }
        FLAC__metadata_object_delete(block);
    }
    zvell_free(reader);
    fclose(in);
    return ok;
}

static void print_tag(void *user, const char *name, const char *value)
{
    fprintf(user, "%s=%s\n", name, value);
}

static FILE *open_output(const char *path)
{
    FILE *out = fopen(path, "wbx");
    if (!out) {
        if (errno == EEXIST)
            fprintf(stderr, "\"%s\" already exists. Choose a new output file.\n", path);
        else
            perror(path);
    }
    return out;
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
        ok = reader && zvell_tags(&info, print_tag, stdout) && !fflush(stdout) && !ferror(stdout);
        zvell_free(reader);
    } else {
        FILE *out = open_output(argv[3]);
        if (!out) {
            fclose(in);
            return 1;
        }
        ok = zvell_set_tag(in, out, argv[4], value);
        if (fclose(out))
            ok = 0;
        if (!ok && remove(argv[3]))
            perror(argv[3]);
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
        return 0;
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
                "  encode  [-j N] input.flac output.zvell   16-bit or 24-bit stereo\n"
#else
                "  encode  input.flac  output.zvell     16-bit or 24-bit stereo\n"
#endif
                "  decode  input.zvell output.flac\n"
                "  tags    input.zvell\n"
                "  tag     input.zvell output.zvell NAME VALUE\n"
                "  untag   input.zvell output.zvell NAME\n"
                "  --version\n"
                "Output files must be new.\n", argv[0]);
        return help ? 0 : 2;
    }
    struct stat input, output;
    if (stat(argv[2], &input)) {
        perror(argv[2]);
        return 1;
    }
    FILE *out = open_output(argv[3]);
    if (!out)
        return 1;
    int ok;
    int encoding = !strcmp(argv[1], "encode");
    if (encoding) {
#ifdef ZVELL_PARALLEL
        int available = omp_get_num_procs();
#pragma omp parallel num_threads(jobs < available ? jobs : available)
        {
#pragma omp single
            { ok = encode(argv[2], out); }
        }
#else
        ok = encode(argv[2], out);
#endif
    } else {
        ok = decode(argv[2], out);
    }
    if (ferror(out) || fflush(out))
        ok = 0;
    if (fclose(out))
        ok = 0;
    if (!ok) {
        fprintf(stderr, "Could not %s \"%s\".\n", argv[1], argv[2]);
        if (remove(argv[3]))
            perror(argv[3]);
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
