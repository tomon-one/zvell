#include <zvell.h>
#include <FLAC/stream_encoder.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void check_tag(void *user, const char *name, const char *value)
{
    assert(!strcmp(name, "TITLE") && !strcmp(value, "Глава 1"));
    ++*(int *)user;
}

/* Round-trip every legal packet length, including partial slices. */
static void check_planes(unsigned bits, unsigned channels)
{
    int32_t left[ZVELL_BLOCK], right[ZVELL_BLOCK];
    int32_t *pcm = malloc(channels * ZVELL_BLOCK * sizeof *pcm);
    assert(pcm);
    int scale = bits == 16 ? 1 : 256;
    for (unsigned i = 0; i < ZVELL_BLOCK; ++i) {
        left[i] = ((int32_t)(i * 13 % 60001) - 30000) * scale;
        right[i] = ((int32_t)(i * 37 % 50003) - 25000) * scale + (int32_t)(i % 31);
    }
    FILE *file = tmpfile();
    assert(file);
    zvell_info info = {.rate = 48000, .bits = bits, .channels = channels};
    zvell_stream *s = zvell_encoder(file, &info);
    assert(s);
    for (unsigned n = 1; n <= ZVELL_BLOCK; ++n) {
        assert(zvell_write(s, left, channels == 1 ? NULL : right, n));
    }
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(file);
    s = zvell_decoder_audio(file, &info);
    assert(s && info.channels == channels && info.bits == bits);
    assert(zvell_read(s, pcm, ZVELL_BLOCK - 1) == -1);
    for (unsigned n = 1; n <= ZVELL_BLOCK; ++n) {
        assert(zvell_read(s, pcm, ZVELL_BLOCK) == (int)n);
        for (unsigned i = 0; i < n; ++i) {
            assert(pcm[channels * i] == left[i]);
            if (channels == 2)
                assert(pcm[2 * i + 1] == right[i]);
        }
    }
    assert(zvell_read(s, pcm, ZVELL_BLOCK) == 0);
    zvell_free(s);
    fclose(file);
    free(pcm);
}

/* A stream inside another file has no header at absolute offset zero. */
static void check_metadata_view(void)
{
    FILE *source = tmpfile(), *container = tmpfile(), *copy = tmpfile();
    assert(source && container && copy);
    uint8_t meta[] = {0x82, 0, 0, 4, 'T', 'E', 'S', 'T'};
    zvell_info info = {.rate = 44100, .bits = 16, .channels = 1,
                       .metadata = meta, .metadata_size = sizeof meta};
    int32_t pcm[ZVELL_BLOCK] = {23, -42};
    zvell_stream *s = zvell_encoder(source, &info);
    assert(s && zvell_write(s, pcm, NULL, 2) && zvell_finish(s));
    zvell_free(s);
    rewind(source);
    assert(fputc(0, container) == 0);
    int c;
    while ((c = fgetc(source)) != EOF)
        assert(fputc(c, container) == c);
    assert(!ferror(source) && !fseek(container, 1, SEEK_SET));
    s = zvell_decoder(container, &info);
    assert(s && info.frames == 2);
    zvell_stream *writer = zvell_encoder(copy, &info);
    assert(writer);
    zvell_release_metadata(s);
    assert(zvell_seek(s, 0) && zvell_read(s, pcm, ZVELL_BLOCK) == 2);
    assert(zvell_write(writer, pcm, NULL, 2) && zvell_finish(writer));
    zvell_free(s);
    zvell_free(writer);
    rewind(source);
    rewind(copy);
    do {
        c = fgetc(source);
        assert(fgetc(copy) == c);
    } while (c != EOF);
    assert(!ferror(source) && !ferror(copy));
    fclose(copy);
    fclose(container);
    fclose(source);
}

static void check_block_limit(void)
{
    uint8_t meta[8 * (ZVELL_MAX_BLOCKS + 1)];
    for (unsigned i = 0; i <= ZVELL_MAX_BLOCKS; ++i)
        memcpy(meta + 8 * i, "\x82\0\0\4TEST", 8);
    for (unsigned count = ZVELL_MAX_BLOCKS; count <= ZVELL_MAX_BLOCKS + 1; ++count) {
        FILE *file = tmpfile();
        assert(file);
        zvell_info info = {.rate = 48000, .bits = 16, .channels = 1,
                           .metadata = meta, .metadata_size = 8 * count};
        zvell_stream *s = zvell_encoder(file, &info);
        if (count == ZVELL_MAX_BLOCKS)
            assert(s && zvell_finish(s));
        else
            assert(!s);
        zvell_free(s);
        fclose(file);
    }
}

static void check_seek(unsigned channels)
{
    FILE *source = tmpfile(), *edited = tmpfile();
    assert(source && edited);
    static int32_t left[ZVELL_BLOCK], right[ZVELL_BLOCK], pcm[2 * ZVELL_BLOCK];
    /* Unknown frame count. Header patching must account for the metadata CRC. */
    const uint8_t meta[] = {0x86, 0, 0, 35, [35] = 3, 10, 20, 30};
    zvell_info info = {.rate = 44100, .bits = 16, .channels = channels,
                       .metadata = meta, .metadata_size = sizeof meta};
    zvell_stream *s = zvell_encoder(source, &info);
    unsigned lengths[] = {7, ZVELL_BLOCK, 1, 512, 504, 31};
    unsigned frames = 0;
    for (unsigned j = 0; j < sizeof lengths / sizeof *lengths; ++j) {
        for (unsigned i = 0; i < lengths[j]; ++i) {
            left[i] = (int32_t)frames++;
            right[i] = -left[i];
        }
        assert(zvell_write(s, left, channels == 1 ? NULL : right, lengths[j]));
    }
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(source);
    assert(zvell_set_tag(source, edited, "TITLE", "Глава 1"));
    for (int mode = 0; mode < 3; ++mode) {
        int audio = mode == 1;
        rewind(edited);
        s = audio ? zvell_decoder_audio(edited, &info) : zvell_decoder(edited, &info);
        assert(s && info.frames == frames && info.channels == channels);
        int tags = 0;
        assert(zvell_tags(&info, check_tag, &tags) && tags == !audio);
        assert(!info.metadata);
        if (!audio) {
            uint8_t image[3];
            unsigned type, size;
            long saved = ftell(edited);
            assert(zvell_metadata_block(&info, 0, &type, &size) == 1 && type == 6 && size == 35);
            assert(zvell_read_metadata(&info, 36, image, sizeof image));
            assert(!memcmp(image, meta + 36, sizeof image));
            assert(zvell_metadata_block(&info, sizeof meta, &type, &size) == 1 && type == 4);
            assert(zvell_metadata_block(&info, info.metadata_size, &type, &size) == 0);
            assert(zvell_metadata_block(&info, info.metadata_size - 1, &type, &size) == -1);
            assert(!zvell_read_metadata(&info, UINT64_MAX, image, 1));
            assert(!zvell_read_metadata(&info, info.metadata_size - 1, image, 2));
            assert(ftell(edited) == saved);
        } else {
            assert(!info.metadata_size && !info.metadata_file);
        }
        if (mode == 2)
            zvell_release_metadata(s);
        unsigned offsets[] = {frames, 7, 6, 8, 7 + ZVELL_BLOCK, frames - 1, 0, 1};
        for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
            unsigned pos = offsets[i];
            assert(zvell_seek(s, pos));
            assert(!zvell_seek(s, frames + 1));
            if (mode == 0) {
                uint8_t image[3];
                tags = 0;
                assert(zvell_tags(&info, check_tag, &tags) && tags == 1);
                assert(zvell_read_metadata(&info, 36, image, sizeof image));
                assert(!memcmp(image, meta + 36, sizeof image));
            }
            int n;
            while ((n = zvell_read(s, pcm, ZVELL_BLOCK)) > 0) {
                for (int j = 0; j < n; ++j, ++pos) {
                    assert(pcm[channels * (unsigned)j] == (int32_t)pos);
                    if (channels == 2)
                        assert(pcm[2 * j + 1] == -(int32_t)pos);
                }
            }
            assert(n == 0 && pos == frames);
        }
        zvell_free(s);
    }
    fclose(source);
    fclose(edited);
}

/* flac's raw input accepts only whole-byte widths. Give the CLI tests
   independent inputs at every depth using the same samples as the C API. */
static void fixture(const zvell_info *info, const int32_t *const planes[])
{
    char name[48];
    snprintf(name, sizeof name, "input-%u-%u.flac", info->channels, info->bits);
    FILE *file = fopen(name, "wbx");
    FLAC__StreamEncoder *enc = FLAC__stream_encoder_new();
    assert(file && enc);
    assert(FLAC__stream_encoder_set_streamable_subset(enc, false));
    assert(FLAC__stream_encoder_set_channels(enc, info->channels));
    assert(FLAC__stream_encoder_set_bits_per_sample(enc, info->bits));
    assert(FLAC__stream_encoder_set_sample_rate(enc, info->rate));
    assert(FLAC__stream_encoder_init_FILE(enc, file, NULL, NULL) == FLAC__STREAM_ENCODER_INIT_STATUS_OK);
    assert(FLAC__stream_encoder_process(enc, planes, (unsigned)info->frames));
    assert(FLAC__stream_encoder_finish(enc));
    FLAC__stream_encoder_delete(enc);
}

static void check_range(unsigned channels, unsigned bits, int fixtures)
{
    enum { N = ZVELL_BLOCK + 129 };
    static int32_t samples[ZVELL_MAX_CHANNELS][N];
    const int32_t *planes[ZVELL_MAX_CHANNELS];
    uint32_t state = 1234;
    int64_t limit = INT64_C(1) << (bits - 1);
    for (unsigned c = 0; c < channels; ++c) {
        planes[c] = samples[c];
        for (unsigned i = 0; i < N; ++i) {
            state = state * 1664525u + 1013904223u;
            samples[c][i] = (int32_t)((int64_t)(state >> (32 - bits)) - limit);
        }
        samples[c][c] = (int32_t)-limit;
        samples[c][c + 8] = (int32_t)(limit - 1);
        samples[c][c + 16] = -1;
        samples[c][c + 24] = 0;
    }
    unsigned rate = bits == 4 ? 1 : bits == 32 ? 1048575 : 44100;
    zvell_info info = {.rate = rate, .bits = bits,
                       .channels = channels, .frames = N};
    if (fixtures && channels <= 8)
        fixture(&info, planes);
    FILE *file = tmpfile();
    assert(file);
    zvell_stream *s = zvell_encoder(file, &info);
    assert(s && zvell_write_planar(s, planes, channels, ZVELL_BLOCK));
    for (unsigned c = 0; c < channels; ++c)
        planes[c] += ZVELL_BLOCK;
    assert(zvell_write_planar(s, planes, channels, N - ZVELL_BLOCK - 1));
    for (unsigned c = 0; c < channels; ++c)
        planes[c] = &samples[c][N - 1];
    assert(zvell_write_planar(s, planes, channels, 1));
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(file);
    zvell_info result;
    s = zvell_decoder(file, &result);
    assert(s && !zvell_is_float(s) && result.channels == channels && result.bits == bits &&
           result.rate == info.rate && result.frames == N);
    uint32_t mask;
    assert(zvell_channel_mask(s, &mask));
    if (channels >= 8)
        assert(mask == (channels == 8 ? 0x63fu : 0));
    int32_t *pcm = malloc(channels * ZVELL_BLOCK * sizeof *pcm);
    assert(pcm);
    unsigned offsets[] = {0, ZVELL_BLOCK, ZVELL_BLOCK - 1, N, 1};
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        unsigned pos = offsets[i];
        assert(zvell_seek(s, pos));
        int n;
        while ((n = zvell_read(s, pcm, ZVELL_BLOCK)) > 0) {
            for (int j = 0; j < n; ++j, ++pos)
                for (unsigned c = 0; c < channels; ++c)
                    assert(pcm[j * channels + c] == samples[c][pos]);
        }
        assert(n == 0 && pos == N);
    }
    free(pcm);
    zvell_free(s);
    fclose(file);
}

static void check_float(unsigned channels, unsigned bits)
{
    static const uint32_t edge32[] = {
        0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x00800000, 0x7f7fffff,
        0x7f800000, 0xff800000, 0x7fc01234, 0x7f800001, 0xff802345, 0xffffffff
    };
    static const uint64_t edge64[] = {
        0, 0x8000000000000000, 1, 0x8000000000000001, 0xfffffffffffff,
        0x10000000000000, 0x7fefffffffffffff, 0x7ff0000000000000, 0xfff0000000000000,
        0x7ff8000012345678, 0x7ff0000000000001, 0xfff0000000000042, UINT64_MAX
    };
    unsigned stride = channels * (bits / 8);
    enum { N = ZVELL_BLOCK + 13 };
    uint8_t *input = malloc(N * stride), *output = malloc(ZVELL_BLOCK * stride);
    FILE *file = tmpfile();
    assert(input && output && file);
    uint32_t state = 111;
    for (unsigned i = 0; i < N * stride; ++i) {
        state = state * 1664525u + 1013904223u;
        input[i] = (uint8_t)(state >> 24);
    }
    if (bits == 32)
        memcpy(input, edge32, sizeof edge32);
    else
        memcpy(input, edge64, sizeof edge64);
    zvell_info info = {.rate = 192000, .bits = bits, .channels = channels};
    zvell_stream *s = zvell_encoder_float(file, &info);
    assert(s && zvell_is_float(s));
    assert(zvell_write_float(s, input, channels, ZVELL_BLOCK));
    assert(zvell_write_float(s, input + ZVELL_BLOCK * stride, channels, 12));
    assert(zvell_write_float(s, input + (N - 1) * stride, channels, 1));
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(file);
    s = zvell_decoder_audio(file, &info);
    assert(s && zvell_is_float(s) && info.frames == N && info.bits == bits && info.channels == channels);
    assert(zvell_read(s, (int32_t *)output, ZVELL_BLOCK) == -1);
    assert(zvell_read_float(s, output, ZVELL_BLOCK - 1) == -1);
    unsigned offsets[] = {0, 1, N, ZVELL_BLOCK - 1, ZVELL_BLOCK, N - 1, 7};
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        unsigned pos = offsets[i];
        assert(zvell_seek(s, pos));
        int n;
        while ((n = zvell_read_float(s, output, ZVELL_BLOCK)) > 0) {
            assert((unsigned)n <= N - pos);
            assert(!memcmp(output, input + pos * stride, (unsigned)n * stride));
            pos += (unsigned)n;
        }
        assert(n == 0 && pos == N);
    }
    zvell_free(s);
    fclose(file);
    free(input);
    free(output);
}

static void check_invalid(void)
{
    FILE *file = tmpfile();
    assert(file);
    zvell_info info = {.rate = 44100, .bits = 16, .channels = 13};
    assert(!zvell_encoder(file, &info));
    info.channels = 3;
    assert(!zvell_encoder_float(file, &info));
    info.bits = 64;
    assert(!zvell_encoder(file, &info));
    zvell_stream *writer = zvell_encoder_float(file, &info);
    const int32_t *bad[] = {NULL, NULL, NULL};
    assert(writer && !zvell_write_planar(writer, bad, 3, 1) && !zvell_finish(writer));
    zvell_free(writer);
    info.bits = 3;
    assert(!zvell_encoder(file, &info));
    info.bits = 33;
    assert(!zvell_encoder(file, &info));
    for (unsigned bits = 4; bits <= 32; ++bits) {
        info.bits = bits;
        int32_t zero = 0, invalid = bits < 32 ? (int32_t)(1u << (bits - 1)) : 0;
        const int32_t *planes[] = {&zero, &zero, bits < 32 ? &invalid : NULL};
        rewind(file);
        zvell_stream *s = zvell_encoder(file, &info);
        assert(s && !zvell_write_planar(s, planes, 3, 1) && !zvell_finish(s));
        zvell_free(s);
    }
    fclose(file);
}

int main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 && !strcmp(argv[1], "--fixtures")));
#ifdef ZVELL_VERSION
    assert(!strcmp(zvell_version(), ZVELL_VERSION));
    assert(zvell_application_type((const uint8_t *)"TEST") == 2);
    assert(zvell_application_type((const uint8_t *)"zvF1") == ZVELL_LITERAL_APPLICATION);
#endif
    check_invalid();
    check_metadata_view();
    check_block_limit();
    for (unsigned channels = 1; channels <= ZVELL_MAX_CHANNELS; ++channels) {
        for (unsigned bits = 4; bits <= 32; ++bits)
            check_range(channels, bits, argc == 2);
        check_float(channels, 32);
        check_float(channels, 64);
    }
    for (unsigned channels = 1; channels <= 2; ++channels) {
        check_planes(16, channels);
        check_planes(24, channels);
        check_seek(channels);
        FILE *file = tmpfile();
        assert(file);
        zvell_info info = {.rate = 44100, .bits = 16, .channels = channels};
        zvell_stream *s = zvell_encoder(file, &info);
        int32_t sample = 0;
        assert(s && !zvell_write(s, &sample, channels == 1 ? &sample : NULL, 1));
        assert(!zvell_finish(s));
        zvell_free(s);
        fclose(file);
    }
    return 0;
}
