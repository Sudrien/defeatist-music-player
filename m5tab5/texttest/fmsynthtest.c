/*
 * fmsynthtest.c -- 10018: the FM synth, and a MIDI file played with it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#define heap_caps_malloc(n, c)    malloc(n)
#define heap_caps_calloc(k, n, c) calloc((k), (n))
#define heap_caps_free(p)         free(p)
#include "../main/fmsynth.c"
#undef N
#undef DECAY
#include "../main/midiplay.c"
#include "../main/midifile.c"

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len, storage_io_class_t cls)
{
    (void)cls;
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int16_t pcm[2 * FMSYNTH_RATE * 4];
#define SEC 1378        /* blocks */

static void ev(fmsynth_t *s, int status, int a, int b)
{
    const midi_event_t e = { .status = (uint8_t)status, .a = (uint8_t)a, .b = (uint8_t)b };
    fmsynth_event(s, &e);
}
static void sx(fmsynth_t *s, const char *p, int n)
{
    const midi_event_t e = { .status = 0xF0, .sysex = (const uint8_t *)p, .sysex_len = (uint32_t)n };
    fmsynth_event(s, &e);
}
static double rms(const int16_t *p, int frames)
{
    double q = 0;
    for (int i = 0; i < frames; i++) q += (double)p[2 * i] * p[2 * i];
    return sqrt(q / frames);
}
/* How much of `hz` there is, of the left. */
static double tone(const int16_t *p, int frames, double hz)
{
    double re = 0, im = 0;
    for (int i = 0; i < frames; i++) {
        re += p[2 * i] * cos(2 * M_PI * hz * i / FMSYNTH_RATE);
        im += p[2 * i] * sin(2 * M_PI * hz * i / FMSYNTH_RATE);
    }
    return hypot(re, im) / frames;
}
static double hz_of(double note) { return 440 * pow(2, (note - 69) / 12); }

int main(void)
{
    fmsynth_t *s = fmsynth_open(32);
    if (!s) return 1;

    /* In tune: more of the note than a quarter tone to either side, with the
     * instruments that are one note and not an effect of several. */
    static const int in_tune[] = { 0, 11, 16, 24, 32, 40, 56, 65, 71, 73, 80, 81, 104 };
    for (size_t i = 0; i < sizeof(in_tune) / sizeof(in_tune[0]); i++) {
        for (int note = 45; note <= 81; note += 12) {
            fmsynth_reset(s);
            ev(s, 0xC0, in_tune[i], 0);
            ev(s, 0x90, note, 100);
            fmsynth_render(s, pcm, SEC / 2);
            double on = 0, off = 0;
            for (int h = 1; h <= 4; h++) {
                on += tone(pcm, 20000, hz_of(note) * h);
                off += tone(pcm, 20000, hz_of(note + 0.5) * h) + tone(pcm, 20000, hz_of(note - 0.5) * h);
            }
            CHECK(on > 1.5 * off, "instrument %d, note %d: %.0f of it, %.0f beside it", in_tune[i], note, on, off);
        }
    }

    /* Every instrument and drum can be heard, and ends. */
    for (int i = 0; i < 175; i++) {
        fmsynth_reset(s);
        const int ch = i < 128 ? 0 : 9;
        ev(s, 0xC0, i & 127, 0);
        ev(s, 0x90 | ch, i < 128 ? 60 : i - 128 + 35, 127);
        fmsynth_render(s, pcm, SEC * 2);
        CHECK(rms(pcm, 2 * FMSYNTH_RATE - 100) > 30, "%d: %.1f", i, rms(pcm, 2 * FMSYNTH_RATE - 100));
        fmsynth_release(s);
        fmsynth_render(s, pcm, SEC);
        fmsynth_skip(s, 60 * SEC);
        CHECK(fmsynth_active(s) == 0, "%d does not end", i);
    }

    /* A bend of two semitones, and of twelve when it is asked for. */
    for (int range = 2; range <= 12; range += 10) {
        fmsynth_reset(s);
        ev(s, 0xC0, 73, 0);
        if (range == 12) { ev(s, 0xB0, 101, 0); ev(s, 0xB0, 100, 0); ev(s, 0xB0, 6, 12); }
        ev(s, 0x90, 60, 100);
        ev(s, 0xE0, 127, 127);
        fmsynth_render(s, pcm, SEC);
        CHECK(tone(pcm, 40000, hz_of(60 + range * 8191 / 8192.0)) > 4 * tone(pcm, 40000, hz_of(60)), "bent by %d", range);
    }

    /* Volume, by 40 log: half is 12 dB. Left and right. */
    double was = 0;
    for (int v = 127; v > 60; v -= 63) {
        fmsynth_reset(s);
        ev(s, 0xC0, 80, 0);
        ev(s, 0xB0, 7, v);
        ev(s, 0x90, 60, 100);
        fmsynth_render(s, pcm, SEC / 2);
        const double r = rms(pcm + 8000, 10000);
        if (was > 0) CHECK(fabs(20 * log10(was / r) - 11.9) < 0.7, "%.1f dB", 20 * log10(was / r));
        was = r;
    }
    ev(s, 0xB0, 10, 127);
    fmsynth_render(s, pcm, SEC / 4);
    CHECK(rms(pcm + 2000, 5000) < 1 && rms(pcm + 2001, 5000) > 100, "all to the right");
    ev(s, 0xB0, 10, 0);
    fmsynth_render(s, pcm, SEC / 4);
    CHECK(rms(pcm + 2001, 5000) < 1 && rms(pcm + 2000, 5000) > 100, "all to the left");

    /* The pedal, and the same note again under it. */
    fmsynth_reset(s);
    ev(s, 0xC0, 80, 0);
    ev(s, 0xB0, 64, 127);
    ev(s, 0x90, 60, 100);
    ev(s, 0x80, 60, 0);
    fmsynth_render(s, pcm, SEC);
    CHECK(rms(pcm + 60000, 10000) > 100, "held by the pedal");
    ev(s, 0xB0, 64, 0);
    fmsynth_render(s, pcm, SEC);
    CHECK(rms(pcm + 60000, 10000) < 1, "and not after it");
    /* Off as soon as on. */
    fmsynth_reset(s);
    ev(s, 0x90, 60, 100);
    ev(s, 0x90, 60, 0);
    fmsynth_render(s, pcm, SEC / 8);
    CHECK(rms(pcm, 4000) > 50, "a note with no length: %.1f", rms(pcm, 4000));

    /* Drums: ended at once they still sound, 42 ends 46, and a GS file can have
     * them on another channel. */
    fmsynth_reset(s);
    ev(s, 0x99, 46, 100);
    const int open_hat = fmsynth_active(s);
    fmsynth_render(s, pcm, 20);
    ev(s, 0x99, 42, 100);
    fmsynth_render(s, pcm, 1);
    CHECK(open_hat > 0 && fmsynth_active(s) <= 2, "%d hi-hats", fmsynth_active(s));
    fmsynth_reset(s);
    sx(s, "\x41\x10\x42\x12\x40\x1A\x15\x02\x0F\xF7", 10);
    ev(s, 0x9A, 38, 100);
    bool drum = false;
    for (int i = 0; i < s->slots; i++) drum |= s->v[i].used && s->v[i].pitch == (float)(k_fmbank[128 + 3][3] + 0);
    CHECK(s->ch[10].drums && !s->ch[9].program && drum, "drums on channel 11");
    sx(s, "\x7E\x7F\x09\x01\xF7", 5);
    CHECK(!s->ch[10].drums, "and General MIDI again");

    /* No more than there are, and never past 16 bits: 32 loud ones. */
    fmsynth_reset(s);
    ev(s, 0xC0, 80, 0);
    ev(s, 0xB0, 7, 127);
    for (int i = 0; i < 60; i++) { ev(s, 0x90, 30 + i, 127); fmsynth_render(s, pcm, 1); }
    CHECK(fmsynth_active(s) <= 32 + 2 && fmsynth_stolen(s) > 60, "%d sound, %u cut", fmsynth_active(s), fmsynth_stolen(s));
    fmsynth_render(s, pcm, SEC);
    int top = 0;
    for (int i = 0; i < SEC * 64; i++) if (abs(pcm[i]) > top) top = abs(pcm[i]);
    CHECK(top > 20000 && top <= 32010, "the top is %d", top);

    /* A skip is the same as the time played: the envelopes are where they
     * would be. */
    fmsynth_t *q = fmsynth_open(32);
    for (int i = 0; q && i < 175; i++) {
        fmsynth_t *const both[2] = { s, q };
        for (int k = 0; k < 2; k++) {
            fmsynth_reset(both[k]);
            ev(both[k], 0xC0, i & 127, 0);
            ev(both[k], i < 128 ? 0x90 : 0x99, i < 128 ? 64 : i - 128 + 35, 100);
        }
        fmsynth_render(s, pcm, 700);
        for (int n = 0; n < 700; n += 7) fmsynth_skip(q, 7);
        fmsynth_render(s, pcm, 1);
        fmsynth_render(q, pcm, 1);
        for (int j = 0; j < 2; j++) {
            if (!s->v[0].used || !q->v[0].used) continue;
            const float a = s->v[0].op[j].att, b = q->v[0].op[j].att;
            CHECK(fabsf(a - b) < 6, "%d: operator %d is at %.1f, and skipped at %.1f", i, j, a, b);
        }
    }
    fmsynth_close(q);

    /* Anything at all. */
    fmsynth_reset(s);
    srand(1);
    for (int i = 0; i < 200000; i++) {
        ev(s, 0x80 | (rand() % 112), rand() & 127, rand() & 127);
        if (i % 50 == 0) fmsynth_render(s, pcm, 1);
        if (i % 700 == 0) fmsynth_skip(s, (uint32_t)(rand() % 3000));
        if (i % 9000 == 0) fmsynth_reset(s);
    }
    fmsynth_close(s);

    /* The file: its length, its end, and a seek that lands on what a play has. */
    FILE *f = fopen("../test_audio_files/65 midi.mid", "rb");
    esp_err_t e;
    midiplay_t *p = f ? midiplay_open(f, STORAGE_IO_PLAYBACK, 32, &e) : NULL;
    CHECK(p, "file 65");
    if (p) {
        const uint64_t frames = midiplay_frames(p);
        CHECK(frames / FMSYNTH_RATE == 14 && midiplay_probe_ms(f, STORAGE_IO_PLAYBACK) / 1000 == 14, "%llu frames", (unsigned long long)frames);
        uint64_t n = 0;
        int got, last = 0;
        while ((got = midiplay_read(p, pcm, 1000)) > 0) { n += (uint64_t)got; last = pcm[2 * got - 1]; }
        CHECK(n == frames && abs(last) < 3, "%llu, ending at %d", (unsigned long long)n, last);
        for (int sec = 11; sec >= 0; sec -= 3) {
            const uint64_t at = midiplay_seek(p, (uint64_t)sec * FMSYNTH_RATE + 9000);
            CHECK(at / FMSYNTH_RATE == (uint64_t)sec, "to %d", sec);
            midiplay_read(p, pcm, 20000);
            const double note = 57 + sec / 2.0;
            CHECK(tone(pcm, 19000, hz_of(note)) > 5 * tone(pcm, 19000, hz_of(note + 0.5)), "second %d", sec);
        }
        CHECK(midiplay_seek(p, 1u << 30) < frames && midiplay_read(p, pcm, 1000) > 0, "past the end");
    }
    midiplay_close(p);
    if (f) fclose(f);

    printf("%s: %d checks, %d failures\n", failures ? "FAILURES" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
