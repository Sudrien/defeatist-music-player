/*
 * midifiletest.c -- 10017: MIDI files, made here a byte at a time.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#define heap_caps_malloc(n, c)    malloc(n)
#define heap_caps_calloc(k, n, c) calloc((k), (n))
#define heap_caps_free(p)         free(p)
#include "../main/midifile.c"

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len, storage_io_class_t cls)
{
    (void)cls;
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t b[20000];
static size_t n, trk;

static void put(const void *p, size_t k) { memcpy(b + n, p, k); n += k; }
#define PUT(...) do { const uint8_t x_[] = { __VA_ARGS__ }; put(x_, sizeof(x_)); } while (0)
static void head(int format, int tracks, int division)
{
    n = 0;
    put("MThd\0\0\0\6", 8);
    PUT(0, (uint8_t)format, 0, (uint8_t)tracks, (uint8_t)(division >> 8), (uint8_t)division);
}
static void track(void) { put("MTrk\0\0\0\0", 8); trk = n; }
static void end(void)
{
    PUT(0, 0xFF, 0x2F, 0);
    const size_t k = n - trk;
    b[trk - 2] = (uint8_t)(k >> 8);
    b[trk - 1] = (uint8_t)k;
}
static void words(int meta, const char *s) { PUT(0, 0xFF, (uint8_t)meta, (uint8_t)strlen(s)); put(s, strlen(s)); }

static midifile_t *load(void)
{
    FILE *f = fmemopen(b, n ? n : 1, "rb");
    if (!f) abort();
    esp_err_t e;
    midifile_t *m = midifile_load(f, STORAGE_IO_PLAYBACK, &e);
    fclose(f);
    if ((m != NULL) != (e == ESP_OK)) abort();
    return m;
}
/* "us:status a b" of all of them. */
static const char *all(midifile_t *m)
{
    static char s[4000];
    size_t at = 0;
    s[0] = 0;
    midi_event_t ev;
    while (m && midifile_next(m, &ev) && at + 60 < sizeof(s)) {
        at += (size_t)snprintf(s + at, sizeof(s) - at, "%llu:%02X %d %d,", (unsigned long long)ev.us, ev.status, ev.a, ev.b);
    }
    return s;
}
#define IS(m, want) do { const char *g_ = all(m); CHECK(!strcmp(g_, want), "'%s'\n  not '%s'", g_, want); } while (0)

static void names(const char *want_title, const char *want_artist)
{
    midifile_t *m = load();
    char t[64], a[64];
    if (!m) { CHECK(0, "it did not load"); return; }
    midifile_names(m, t, sizeof(t), a, sizeof(a));
    CHECK(!strcmp(t, want_title) && !strcmp(a, want_artist), "'%s' by '%s'", t, a);
    midifile_free(m);
}

int main(void)
{
    /* Two tracks, a tempo that changes, a status left out, and a note that
     * ends by velocity 0. 96 to a quarter: at first 500000 us. */
    head(1, 2, 96);
    track();
    PUT(96, 0xFF, 0x51, 3, 0x0F, 0x42, 0x40);           /* 1000000 */
    end();
    track();
    PUT(0, 0xC1, 5);
    PUT(0, 0x91, 60, 100);
    PUT(48, 64, 101);                                   /* running */
    PUT(0, 0xFF, 6, 1, 'x');                            /* does not end it */
    PUT(0x81, 0x10, 60, 0);                             /* 144 more */
    PUT(0, 0xF0, 5, 0x7E, 0x7F, 9, 1, 0xF7);
    PUT(0, 0xE1, 0, 0x50);
    end();
    midifile_t *m = load();
    CHECK(m && midifile_tracks(m) == 2, "two tracks");
    static const char two[] = "0:C1 5 0,0:91 60 100,250000:91 64 101,1500000:91 60 0,1500000:F0 0 0,1500000:E1 0 80,";
    IS(m, two);
    if (m) {
        CHECK(midifile_end_us(m) == 1500000, "ends at %llu", (unsigned long long)midifile_end_us(m));
        midifile_rewind(m);
        IS(m, two);
    }
    midifile_free(m);

    /* Cut anywhere, and with any byte changed, it ends and stays inside. */
    const size_t whole = n;
    int plays = 0;
    for (n = 0; n < whole; n++) { m = load(); if (m) { all(m); plays++; } midifile_free(m); }
    CHECK(plays > 5, "a cut one plays what it has: %d", plays);
    n = whole;
    for (size_t i = 0; i < whole; i++) {
        const uint8_t was = b[i];
        for (int v = 0; v < 256; v++) {
            b[i] = (uint8_t)v;
            m = load();
            if (m) { char t[8], a[8]; all(m); midifile_names(m, t, sizeof(t), a, sizeof(a)); }
            midifile_free(m);
        }
        b[i] = was;
    }

    /* Frames: 25 of 40 are milliseconds, 29 of 100 are 30000/1001. A tempo
     * says nothing then. */
    head(0, 1, 0xE728);
    track();
    PUT(0, 0xFF, 0x51, 3, 0x0F, 0x42, 0x40);
    PUT(0x87, 0x68, 0x90, 60, 1);                       /* 1000 */
    end();
    m = load(); IS(m, "1000000:90 60 1,"); midifile_free(m);
    head(0, 1, 0xE364);
    track(); PUT(0x97, 0x38, 0x90, 60, 1); end();       /* 3000 */
    m = load(); IS(m, "1001000:90 60 1,"); midifile_free(m);

    /* Format 2: the first. And a chunk that is not a track. */
    head(2, 2, 96);
    put("XFIH\0\0\0\2ab", 10);
    track(); PUT(0, 0x90, 60, 1); PUT(96, 0x80, 60, 1); end();
    track(); PUT(0, 0x90, 61, 1); PUT(96, 0x80, 61, 1); end();
    m = load(); IS(m, "0:90 60 1,500000:80 60 1,"); midifile_free(m);

    /* Damage: a data byte with no status, and a time days on. */
    head(0, 1, 96);
    track(); PUT(0, 0x90, 60, 1); PUT(96, 0x80, 60, 1); PUT(0, 0xF0, 1, 0xF7); PUT(0, 60, 1); end();
    m = load(); IS(m, "0:90 60 1,500000:80 60 1,500000:F0 0 0,"); midifile_free(m);
    head(0, 1, 1);
    track(); PUT(0, 0x90, 60, 1); PUT(1, 0x80, 60, 1); PUT(0xFF, 0xFF, 0xFF, 0x7F, 0x90, 61, 1); end();
    m = load(); IS(m, "0:90 60 1,500000:80 60 1,"); midifile_free(m);

    /* Refused: nothing to hear, no division, no track. */
    head(0, 1, 96); track(); PUT(0, 0xC0, 1); end();
    CHECK(!load(), "it has no notes");
    head(0, 1, 0); track(); PUT(1, 0x90, 60, 1); end();
    CHECK(!load(), "it has no division");
    head(0, 0, 96); put("XFIH\0\0\0\2ab", 10);
    CHECK(!load(), "it has no track");

    /* 10021: arranged twice, for Windows 3: 13 to 16 with 1 to 10. Not so if
     * they are their own, or if 11 is used. */
    for (int kind = 0; kind < 3; kind++) {
        head(0, 1, 96);
        track();
        for (int i = 0; i < 20; i++) {
            PUT(kind == 1 ? 24 : 48, 0x90, 60, 90); PUT(0, 0x99, 36, 90);
            PUT(kind == 1 ? 24 : 0, 0x9C, 60, 90); PUT(0, 0x9F, 36, 90);
            if (kind == 2) PUT(0, 0x9A, 67, 90);
        }
        PUT(96, 0x80, 60, 0); PUT(96, 0x8C, 60, 0);
        end();
        m = load();
        int low = 0, high = 0;
        midi_event_t ev;
        while (m && midifile_next(m, &ev)) { if ((ev.status & 15) >= 12) high++; else low++; }
        CHECK(low == (kind == 2 ? 61 : 41) && high == (kind ? 41 : 0), "kind %d: %d and %d", kind, low, high);
        CHECK(m && (midifile_end_us(m) == 5500000) == !kind, "ends at %llu", m ? (unsigned long long)midifile_end_us(m) : 0ull);
        midifile_free(m);
    }

#define NOTE PUT(0, 0x90, 60, 1); PUT(1, 0x80, 60, 1)
    head(1, 1, 96); track(); words(3, "  Caf\xE9 "); NOTE; end();
    names("Café", "");
    head(1, 1, 96); track(); words(3, "Café"); NOTE; end();
    names("Café", "");
    head(1, 1, 96); track(); words(3, "\x83\x65\x83\x58"); NOTE; end();        /* Shift-JIS */
    names("", "");
    head(1, 1, 96); track(); words(3, "Tempo Track"); NOTE; end();
    names("", "");
    head(1, 2, 96); track(); words(3, "Soft karaoke"); end();
    track(); words(3, "Words"); words(1, "@KMIDI KARAOKE FILE"); words(1, "@TA Song"); words(1, "@TA Singer"); NOTE; end();
    names("A Song", "A Singer");

    printf("%s: %d checks, %d failures\n", failures ? "FAILURES" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
