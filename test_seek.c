#include <zvell.h>
#include <assert.h>
#include <string.h>

static void check_tag(void *user, const char *name, const char *value)
{
    assert(!strcmp(name, "TITLE") && !strcmp(value, "Глава 1"));
    ++*(int *)user;
}

/* Exercise every whole-slice permutation and its odd tail. */
static void check_planes(unsigned bits)
{
    int32_t left[ZVELL_BLOCK], right[ZVELL_BLOCK], pcm[2 * ZVELL_BLOCK];
    int scale = bits == 16 ? 1 : 256;
    for (unsigned i = 0; i < ZVELL_BLOCK; ++i) {
        left[i] = ((int32_t)(i * 13 % 60001) - 30000) * scale;
        right[i] = ((int32_t)(i * 37 % 50003) - 25000) * scale + (int32_t)(i % 31);
    }
    FILE *file = tmpfile();
    assert(file);
    zvell_info info = {.rate = 48000, .bits = bits, .channels = 2};
    zvell_stream *s = zvell_encoder(file, &info);
    assert(s);
    for (unsigned n = 128; n <= ZVELL_BLOCK; n += 128) {
        assert(zvell_write(s, left, right, n - 1));
        assert(zvell_write(s, left, right, n));
    }
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(file);
    s = zvell_decoder_audio(file, &info);
    assert(s);
    for (unsigned n = 128; n <= ZVELL_BLOCK; n += 128) {
        for (unsigned len = n - 1; len <= n; ++len) {
            assert(zvell_read(s, pcm, ZVELL_BLOCK) == (int)len);
            for (unsigned i = 0; i < len; ++i)
                assert(pcm[2 * i] == left[i] && pcm[2 * i + 1] == right[i]);
        }
    }
    assert(zvell_read(s, pcm, ZVELL_BLOCK) == 0);
    zvell_free(s);
    fclose(file);
}

int main(void)
{
#ifdef ZVELL_VERSION
    assert(!strcmp(zvell_version(), ZVELL_VERSION));
#endif
    check_planes(16);
    check_planes(24);
    FILE *source = tmpfile(), *edited = tmpfile();
    assert(source && edited);
    static int32_t left[ZVELL_BLOCK], right[ZVELL_BLOCK], pcm[2 * ZVELL_BLOCK];
    zvell_info info = {.rate = 44100, .bits = 16, .channels = 2};
    zvell_stream *s = zvell_encoder(source, &info);
    unsigned lengths[] = {7, ZVELL_BLOCK, 1, 512, 504, 31};
    unsigned frames = 0;
    for (unsigned j = 0; j < sizeof lengths / sizeof *lengths; ++j) {
        for (unsigned i = 0; i < lengths[j]; ++i) {
            left[i] = (int32_t)frames++;
            right[i] = -left[i];
        }
        assert(zvell_write(s, left, right, lengths[j]));
    }
    assert(zvell_finish(s));
    zvell_free(s);
    rewind(source);
    assert(zvell_set_tag(source, edited, "TITLE", "Глава 1"));
    for (int audio = 0; audio <= 1; ++audio) {
        rewind(edited);
        s = audio ? zvell_decoder_audio(edited, &info) : zvell_decoder(edited, &info);
        assert(s && info.frames == frames);
        int tags = 0;
        assert(zvell_tags(&info, check_tag, &tags) && tags == !audio);
        zvell_release_metadata(s);
        unsigned offsets[] = {frames, 7, 6, 8, 7 + ZVELL_BLOCK, frames - 1, 0, 1};
        for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
            unsigned pos = offsets[i];
            assert(zvell_seek(s, pos));
            assert(!zvell_seek(s, frames + 1));
            int n;
            while ((n = zvell_read(s, pcm, ZVELL_BLOCK)) > 0) {
                for (int j = 0; j < n; ++j, ++pos) {
                    assert(pcm[2 * j] == (int32_t)pos);
                    assert(pcm[2 * j + 1] == -(int32_t)pos);
                }
            }
            assert(n == 0 && pos == frames);
        }
        zvell_free(s);
    }
    fclose(source);
    fclose(edited);
    return 0;
}
