/*
 * id3chaptest.c -- 10016: chapters from an MP3's ID3v2 tag.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#define heap_caps_malloc(n, c) malloc(n)
#include "../main/id3chap.c"

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len, storage_io_class_t cls)
{
    (void)cls;
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t b[60000];
static size_t n;
static int ver;

static void p32(uint32_t v) { for (int i = 24; i >= 0; i -= 8) b[n++] = (uint8_t)(v >> i); }
static void size_at(size_t at, uint32_t v)
{
    const size_t was = n;
    n = at;
    p32(ver >= 4 ? (v & 0x7F) | (v & 0x3F80) << 1 | (v & 0x1FC000) << 2 : v);
    n = was;
}
static size_t frame(const char *id) { memcpy(b + n, id, 4); n += 10; return n; }
static void done(size_t at) { size_at(at - 6, (uint32_t)(n - at)); }
static void start(int v) { memset(b, 0, sizeof(b)); memcpy(b, "ID3", 3); b[3] = (uint8_t)(ver = v); n = 10; }
static void finish(void)
{
    const int was = ver;
    n += 50;                            /* padding */
    ver = 4;                            /* the tag's own is always so */
    size_at(6, (uint32_t)(n - 10));
    ver = was;
}
static void chap(uint32_t ms, const void *title, size_t len, size_t picture)
{
    static int k;
    const size_t c = frame("CHAP");
    n += (size_t)sprintf((char *)b + n, "chp%d", k++) + 1;
    p32(ms); p32(ms + 1000); p32(UINT32_MAX); p32(UINT32_MAX);
    if (picture) { const size_t a = frame("APIC"); memset(b + n, 0x55, picture); n += picture; done(a); }
    if (title) { const size_t a = frame("TIT2"); memcpy(b + n, title, len); n += len; done(a); }
    done(c);
}
static chapters_t *get(void)
{
    FILE *f = fmemopen(b, n, "rb");
    if (!f) abort();
    chapters_t *t = id3_chapters(f);
    fclose(f);
    return t;
}

int main(void)
{
    for (int v = 3; v <= 4; v++) {
        start(v);
        size_t a = frame("TIT2"); memcpy(b + n, "\3An Episode", 11); n += 11; done(a);
        chap(60000, "\1\xFF\xFE" "e\0\xE5\x65", 7, 0);      /* UTF-16, and out of order */
        chap(0, "\3Intro", 6, 0);
        chap(30000, NULL, 0, 300);                          /* only a picture */
        chap(90500, "\0Caf\xE9", 5, 20000);                 /* Latin-1, after a picture */
        chap(UINT32_MAX, "\3Nowhere", 8, 0);
        finish();
        chapters_t *t = get();
        CHECK(t && t->n == 3, "v2.%d: %d chapters", v, t ? t->n : 0);
        if (t && t->n == 3) {
            CHECK(t->c[0].ms == 0 && t->c[1].ms == 60000 && t->c[2].ms == 90500, "the times");
            CHECK(!strcmp(t->c[0].title, "Intro") && !strcmp(t->c[1].title, "e日") &&
                  !strcmp(t->c[2].title, "Café"), "'%s' '%s' '%s'", t->c[0].title, t->c[1].title, t->c[2].title);
        }
        free(t);

        const size_t whole = n;                             /* cut short, and changed */
        for (n = 0; n < whole; n += n < 300 ? 1 : 97) free(get());
        n = whole;
        for (size_t i = 0; i < whole; i += i < 700 ? 1 : 41) {
            const uint8_t was = b[i];
            b[i] = 0xFF; free(get());
            b[i] = 0;    free(get());
            b[i] = (uint8_t)(was ^ 0x40); free(get());
            b[i] = was;
        }
    }

    start(3);                                               /* none is titled: all count */
    chap(0, NULL, 0, 0); chap(5000, NULL, 0, 0); chap(5000, "\3Named", 6, 0);
    finish();
    chapters_t *t = get();
    CHECK(!t, "one is titled, and one is not two");
    free(t);
    start(3); chap(0, NULL, 0, 0); chap(5000, NULL, 0, 0); finish();
    t = get();
    CHECK(t && t->n == 2 && !t->c[1].title[0], "two with no title");
    free(t);
    start(3); for (uint32_t i = 0; i < 300; i++) chap(i * 1000, "\3x", 2, 0); finish();
    t = get();
    CHECK(t && t->n == CHAPTERS_MAX && t->c[255].ms == 255000, "300 of them");
    free(t);
    start(2); finish();
    CHECK(!get(), "v2.2");

    FILE *f = fopen("../test_audio_files/64 mp3-chapters.mp3", "rb");
    t = f ? id3_chapters(f) : NULL;
    CHECK(t && t->n == 3 && t->c[1].ms == 4000 && !strcmp(t->c[2].title, "Three"), "file 64: %d", t ? t->n : 0);
    free(t);
    if (f) fclose(f);

    printf("%s: %d checks, %d failures\n", failures ? "FAILURES" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
