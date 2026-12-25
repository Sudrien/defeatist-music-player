/*
 * decode_check.c -- the Tab5's decoder.c on Linux, over
 * m5tab5/test_audio_files.
 *
 *     decode_check <folder>         check every file it knows; 0 if all pass
 *     decode_check -f <file>...     decode what is named and say what it is
 *
 * The files are one sound in many formats: the left channel is a tone
 * that steps up in pitch once a second (build/gen.py). So the pitch in
 * the middle of a second says which second it is, at any rate and through
 * any lossy codec, and this counts its zero crossings:
 *
 *   - every second of the file, played through, is the second it should be;
 *   - after a seek, the sound is that of where decoder.c says it landed.
 *
 * The expected pitch is gen.py's formula, not another file decoded by the
 * code under test.
 *
 * SPDX-License-Identifier: MIT
 */
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decoder.h"
#include "esp_log.h"

typedef enum { PLAYS, NO_SEEK, REFUSED } how_t;

static const struct {
    const char *name;
    how_t  how;
    int    rate, ch;
    double sec, slack;      /* length, and how far off a codec's padding may put it */
    int    tone;            /* 1: check the pitch; 2: but not of the last 2 s */
} k_files[] = {
    { "01 wav-pcm16.wav",            PLAYS,   44100, 2, 60,    0,     1 },
    { "02 wav-pcm24.wav",            PLAYS,   44100, 2, 60,    0,     1 },
    { "03 mp3-cbr-noxing.mp3",       PLAYS,   44100, 2, 60,    0.06,  1 },
    { "04 mp3-vbr-xing.mp3",         PLAYS,   44100, 2, 60,    0.06,  1 },
    { "05 flac.flac",                PLAYS,   44100, 2, 60,    0,     1 },
    { "06 ogg-vorbis.ogg",           PLAYS,   44100, 2, 60,    0,     1 },
    { "07 opus.opus",                PLAYS,   48000, 2, 60,    0,     1 },
    { "08 aac-adts.aac",             NO_SEEK, 44100, 2, 60,    0.06,  1 },
    { "09 m4a-aac.m4a",              PLAYS,   44100, 2, 60,    0.06,  1 },
    { "10 m4a-alac.m4a",             PLAYS,   44100, 2, 60,    0,     1 },
    { "11 ts-aac.ts",                PLAYS,   44100, 2, 60,    0.06,  1 },
    { "12 mp3-bigart-noxing.mp3",    PLAYS,   44100, 2, 60,    0.06,  1 },
    { "13 flac-short-3s.flac",       PLAYS,   44100, 2, 3,     0,     1 },
    { "14 wav-mono-22k.wav",         PLAYS,   22050, 1, 60,    0,     0 },
    { "15 aac-adts-cbr.aac",         PLAYS,   44100, 2, 60,    0.12,  1 },
    { "16 m4a-aac-fragmented.m4a",   REFUSED, 0, 0, 0, 0, 0 },
    { "17 ts-aac-spliced.ts",        NO_SEEK, 44100, 2, 60,    0.12,  1 },
    { "18 ogg-vorbis-chained.ogg",   PLAYS,   44100, 2, 20,    0,     1 },
    { "19 wav-pcm32.wav",            PLAYS,   44100, 2, 10,    0,     1 },
    { "20 wav-float32.wav",          PLAYS,   44100, 2, 10,    0,     1 },
    { "21 flac-24bit.flac",          PLAYS,   44100, 2, 60,    0,     1 },
    { "28 wav-ima-adpcm.wav",        PLAYS,   44100, 2, 60,    0,     1 },
    { "30 m4a-opus.m4a",             PLAYS,   48000, 2, 60,    0,     1 },
    { "31 m4a-mp3.m4a",              PLAYS,   44100, 2, 60,    0.06,  1 },
    { "32 aiff-pcm16.aiff",          PLAYS,   44100, 2, 60,    0,     1 },
    { "35 aifc-fl32.aifc",           PLAYS,   44100, 2, 5,     0,     1 },
    { "37 wav-ulaw.wav",             PLAYS,   44100, 2, 5,     0,     1 },
    { "40 mp2.mp2",                  PLAYS,   44100, 2, 60,    0.06,  1 },
    { "41 dsf-dsd64.dsf",            PLAYS,   44100, 2, 30,    0,     1 },
    { "43 dsf-dsd256.dsf",           PLAYS,   44100, 2, 3,     0,     1 },
    { "45 dff-dsd64.dff",            PLAYS,   44100, 2, 5,     0,     1 },
    { "47 dff-dst.dff",              REFUSED, 0, 0, 0, 0, 0 },
    { "48 ape-normal.ape",           PLAYS,   44100, 2, 60,    0,     1 },
    { "54 ape-24bit.ape",            PLAYS,   44100, 2, 20,    0,     1 },
    { "57 mp4-film-tracks.mp4",      PLAYS,   44100, 2, 10,    0.06,  1 },
    { "58 m4b-chapters.m4b",         PLAYS,   44100, 2, 10,    0.06,  1 },
    { "59 mov-aac.mov",              PLAYS,   44100, 2, 10,    0.06,  1 },
    { "60 ogg-vorbis.oga",           PLAYS,   44100, 2, 10,    0.06,  1 },
    { "61 wavpack.wv",               PLAYS,   44100, 2, 6,     0,     1 },
    { "62 wavpack-24bit-hybrid.wv",  PLAYS,   48000, 2, 6,     0.01,  1 },
    { "63 wavpack-float.wv",         PLAYS,   44100, 2, 4,     0,     1 },
    { "64 mp3-chapters.mp3",         PLAYS,   44100, 2, 12,    0.06,  1 },
    { "65 midi.mid",                 PLAYS,   44100, 2, 14,    0.01,  2 },
    { "66 midi-band.kar",            PLAYS,   44100, 2, 21.29, 0.01,  0 },
};

static int s_bad;

static void __attribute__((format(printf, 2, 3))) bad(const char *name, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL %s: ", name);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_bad++;
}

/* To the end, or to `frames` of it. NULL on an error. */
static int16_t *pull(decoder_t *d, decoder_info_t *fi, size_t frames, size_t *got)
{
    size_t n = 0, cap = 0;
    int16_t *pcm = NULL;
    for (;;) {
        if (cap - n < DECODER_MAX_INT16) {
            cap = cap ? cap * 2 : 4 * DECODER_MAX_INT16;
            int16_t *p = realloc(pcm, cap * sizeof *p);
            if (!p) abort();
            pcm = p;
        }
        const int r = decoder_read(d, pcm + n, DECODER_MAX_INT16, fi);
        if (r < 0) {
            free(pcm);
            return NULL;
        }
        n += (size_t)r;
        if (r == 0 || (frames && n / (size_t)fi->channels >= frames)) break;
    }
    *got = fi->channels ? n / (size_t)fi->channels : 0;
    return pcm;
}

/* Hz, over 0.6 s of the left channel from frame `at`: whole cycles
 * between the first and last upward crossings. A 1 % band around zero is
 * ignored, for what a codec leaves there. */
static double pitch(const int16_t *pcm, size_t frames, int ch, int rate, size_t at)
{
    const size_t end = at + (size_t)(0.6 * rate);
    if (end > frames) return 0;
    size_t first = 0, last = 0;
    int cycles = -1;
    bool low = false;
    for (size_t i = at; i < end; i++) {
        const int v = pcm[i * (size_t)ch];
        if (v < -330) low = true;
        if (v > 330 && low) {
            low = false;
            if (cycles++ < 0) first = i;
            last = i;
        }
    }
    return cycles > 0 ? (double)cycles * rate / (double)(last - first) : 0;
}

/* A second is 2.9 % from the next; under half of that is that second. */
static bool is_second(double hz, int sec)
{
    return fabs(hz / (220.0 * pow(2, sec / 24.0)) - 1) < 0.012;
}

static void check(const char *dir, size_t i)
{
    const char *name = k_files[i].name;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    const int was = s_bad;

    decoder_t *d = decoder_open(path);
    if (k_files[i].how == REFUSED) {
        if (d) bad(name, "opened, and should be refused");
        else printf("ok   %-30s refused, as it should be\n", name);
        if (d) decoder_close(d);
        return;
    }
    if (!d) {
        bad(name, "would not open");
        return;
    }
    decoder_info_t fi = {0};
    size_t n;
    int16_t *pcm = pull(d, &fi, 0, &n);
    if (!pcm) {
        bad(name, "stopped on an error");
        decoder_close(d);
        return;
    }
    const double sec = fi.sample_rate ? (double)n / fi.sample_rate : 0;
    if (fi.sample_rate != k_files[i].rate || fi.channels != k_files[i].ch) {
        bad(name, "%d Hz, %d channels", fi.sample_rate, fi.channels);
    }
    if (fabs(sec - k_files[i].sec) > k_files[i].slack) {
        bad(name, "%.5f s long, not %.5f", sec, k_files[i].sec);
    }
    if (k_files[i].tone) {
        for (int s = 0; s < (int)k_files[i].sec - (k_files[i].tone == 2 ? 2 : 0); s++) {
            const double hz = pitch(pcm, n, fi.channels, fi.sample_rate,
                                    (size_t)((s + 0.25) * fi.sample_rate));
            if (!is_second(hz, s)) {
                bad(name, "second %d sounds at %.1f Hz", s, hz);
                break;
            }
        }
    }
    free(pcm);

    /* From the end, where the play left it: forward, back, and to 0. */
    const int len = (int)k_files[i].sec;
    const int to[] = { len * 2 / 3, len / 3, 0 };
    for (size_t k = 0; k < sizeof to / sizeof to[0]; k++) {
        uint32_t cs = 0;
        const esp_err_t e = decoder_seek_sec_at_cs(d, (uint32_t)to[k], &cs);
        if (k_files[i].how == NO_SEEK) {
            if (e == ESP_OK) bad(name, "a seek was taken, and it has no way to");
            break;
        }
        if (e != ESP_OK) {
            bad(name, "the seek to %d s failed (%s)", to[k], esp_err_to_name(e));
            break;
        }
        const double at = cs / 100.0;
        if (fabs(at - to[k]) > 1.0) bad(name, "the seek to %d s landed at %.2f", to[k], at);
        pcm = pull(d, &fi, (size_t)fi.sample_rate * 2, &n);
        if (!pcm) {
            bad(name, "nothing after the seek to %d s", to[k]);
            break;
        }
        /* The first whole second after the landing, so that a page or a
         * frame of slack does not matter and a second of error does. */
        const int s = (int)ceil(at);
        const double hz = pitch(pcm, n, fi.channels, fi.sample_rate,
                                (size_t)((s - at + 0.2) * fi.sample_rate));
        if (k_files[i].tone && s < len && !is_second(hz, s)) {
            bad(name, "after a seek to %d s, landed %.2f, second %d sounds at %.1f Hz",
                to[k], at, s, hz);
        }
        free(pcm);
    }
    decoder_close(d);

    /* And from a block in, with the decoder's own buffers full: none of
     * what was in them is heard after. */
    if (k_files[i].tone && k_files[i].how == PLAYS && (d = decoder_open(path))) {
        static int16_t block[DECODER_MAX_INT16];
        uint32_t cs = 0;
        const int s = to[0];
        if (decoder_read(d, block, DECODER_MAX_INT16, &fi) > 0 &&
            decoder_seek_sec_at_cs(d, (uint32_t)s, &cs) == ESP_OK &&
            (pcm = pull(d, &fi, (size_t)fi.sample_rate * 2, &n))) {
            const double hz = pitch(pcm, n, fi.channels, fi.sample_rate,
                                    (size_t)((ceil(cs / 100.0) - cs / 100.0 + 0.1) * fi.sample_rate));
            if (!is_second(hz, (int)ceil(cs / 100.0))) {
                bad(name, "a block in, a seek to %d s sounds at %.1f Hz", s, hz);
            }
            free(pcm);
        } else {
            bad(name, "no seek to %d s a block in", s);
        }
        decoder_close(d);
    }
    if (s_bad == was) {
        printf("ok   %-30s %-5s %d Hz %d ch %.3f s%s\n", name, fi.codec, fi.sample_rate,
               fi.channels, sec, k_files[i].how == NO_SEEK ? ", no seek" : "");
    }
}

static int show(const char *path)
{
    const int64_t t0 = esp_timer_get_time();
    decoder_t *d = decoder_open(path);
    if (!d) {
        printf("%s: will not open\n", path);
        return 1;
    }
    static int16_t pcm[DECODER_MAX_INT16];
    decoder_info_t fi = {0};
    uint64_t n = 0;
    int r;
    while ((r = decoder_read(d, pcm, DECODER_MAX_INT16, &fi)) > 0) n += (uint64_t)r;
    decoder_close(d);
    const double took = (double)(esp_timer_get_time() - t0) / 1e6;
    const double sec = fi.channels && fi.sample_rate
                     ? (double)n / fi.channels / fi.sample_rate : 0;
    printf("%s: %s, %d Hz, %d ch, %.3f s in %.3f s (%.1fx)%s\n", path, fi.codec,
           fi.sample_rate, fi.channels, sec, took, sec / took, r < 0 ? ", then an error" : "");
    return r < 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (getenv("DEFEATIST_LOG")) compat_log_level = (esp_log_level_t)atoi(getenv("DEFEATIST_LOG"));
    if (argc > 2 && strcmp(argv[1], "-f") == 0) {
        int failed = 0;
        for (int i = 2; i < argc; i++) failed |= show(argv[i]);
        return failed;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test_audio_files> | -f <file>...\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof k_files / sizeof k_files[0]; i++) check(argv[1], i);
    printf(s_bad ? "%d FAILED\n" : "all passed\n", s_bad);
    return s_bad != 0;
}
