#define _POSIX_C_SOURCE 200809L
#include "zvell.h"

#include <FLAC/stream_decoder.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int32_t pcm[ZVELL_MAX_CHANNELS * ZVELL_BLOCK];
static int emit, failed;
static volatile uint32_t last_sample;

static void output(unsigned samples)
{
    last_sample = (uint32_t)pcm[samples - 1];
    if (emit && fwrite(pcm, sizeof *pcm, samples, stdout) != samples)
        failed = 1;
}

static FLAC__StreamDecoderWriteStatus copy_pcm(const FLAC__StreamDecoder *decoder,
        const FLAC__Frame *frame, const FLAC__int32 *const samples[], void *user)
{
    (void)decoder;
    (void)user;
    unsigned n = frame->header.blocksize, channels = frame->header.channels;
    if (!channels || channels > ZVELL_MAX_CHANNELS || !n || n > 65536)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    for (unsigned start = 0; start < n; start += ZVELL_BLOCK) {
        unsigned count = n - start;
        if (count > ZVELL_BLOCK)
            count = ZVELL_BLOCK;
        if (channels == 1) {
            memcpy(pcm, samples[0] + start, count * sizeof *pcm);
        } else if (channels == 2) {
            for (unsigned i = 0; i < count; ++i) {
                pcm[2 * i] = samples[0][start + i];
                pcm[2 * i + 1] = samples[1][start + i];
            }
        } else {
            for (unsigned i = 0; i < count; ++i)
                for (unsigned c = 0; c < channels; ++c)
                    pcm[channels * i + c] = samples[c][start + i];
        }
        output(channels * count);
    }
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void flac_error(const FLAC__StreamDecoder *d, FLAC__StreamDecoderErrorStatus e, void *u)
{
    (void)d;
    (void)e;
    (void)u;
    failed = 1;
}

static int read_file(const char *path)
{
    const char *suffix = strrchr(path, '.');
    if (suffix && !strcmp(suffix, ".flac")) {
        FLAC__StreamDecoder *d = FLAC__stream_decoder_new();
        if (!d)
            return 0;
        int ok = FLAC__stream_decoder_init_file(d, path, copy_pcm, NULL, flac_error, NULL)
                == FLAC__STREAM_DECODER_INIT_STATUS_OK &&
            FLAC__stream_decoder_process_until_end_of_stream(d) && FLAC__stream_decoder_finish(d);
        FLAC__stream_decoder_delete(d);
        return ok && !failed;
    }
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    zvell_info info;
    zvell_stream *s = zvell_decoder_audio(file, &info);
    if (!s) {
        fclose(file);
        return 0;
    }
    int n;
    if (zvell_is_float(s)) {
        unsigned step = info.bits / 8;
        uint8_t *words = malloc(info.channels * ZVELL_BLOCK * step);
        n = -1;
        if (words) {
            while ((n = zvell_read_float(s, words, ZVELL_BLOCK)) > 0) {
                unsigned samples = info.channels * (unsigned)n;
                last_sample = words[samples * step - 1];
                if (emit && fwrite(words, step, samples, stdout) != samples)
                    failed = 1;
            }
            free(words);
        }
    } else {
        while ((n = zvell_read(s, pcm, ZVELL_BLOCK)) > 0)
            output(info.channels * (unsigned)n);
    }
    zvell_free(s);
    fclose(file);
    return !n && !failed;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* Each triplet is FLAC -5, FLAC -8, ZVELL. Rotate the first format across
   passes. The optional binary dump is a separate, untimed correctness check. */
int main(int argc, char **argv)
{
    emit = argc > 1 && !strcmp(argv[1], "--pcm");
    int first = 1 + emit;
    if (argc <= first || (!emit && (argc - first) % 3)) {
        fprintf(stderr, "Usage: bench [-5.flac -8.flac .zvell]... or bench --pcm files...\n");
        return 2;
    }
    for (int pass = 0; pass < (emit ? 1 : 7); ++pass) {
        for (int i = first; i < argc; ++i) {
            int index = emit ? i : first + (i - first) / 3 * 3 + (i - first + pass) % 3;
            double start = now();
            if (!read_file(argv[index])) {
                fprintf(stderr, "Decode error: %s\n", argv[index]);
                return 1;
            }
            if (pass)
                printf("%d\t%s\t%.9f\n", pass, argv[index], now() - start);
        }
    }
    return fflush(stdout) != 0;
}
