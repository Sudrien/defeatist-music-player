/*
 * apetagtest.c -- 10012: APEv2 tags, by way of covertag.c.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../main/covertag.c"

/* 10019: covertag.c's other kind, which midifiletest.c has. */
midifile_t *midifile_load(FILE *f, storage_io_class_t cls, esp_err_t *err) { (void)f; (void)cls; *err = ESP_FAIL; return NULL; }
void midifile_free(midifile_t *m) { (void)m; }
void midifile_names(const midifile_t *m, char *t, size_t tn, char *a, size_t an) { (void)m; (void)t; (void)tn; (void)a; (void)an; }

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len, storage_io_class_t cls)
{
    (void)cls;
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}
esp_err_t albumart_extract_at(FILE *f, storage_io_class_t prio, long at, uint8_t **out, size_t *out_len)
{
    (void)f; (void)prio; (void)at; (void)out; (void)out_len;
    return ESP_ERR_NOT_FOUND;
}
bool albumart_is_supported_image(const uint8_t *d, size_t len) { (void)d; return len > 0; }
esp_err_t id3_read_tags_ext(FILE *f, long at, id3_tags_t *out, tag_extra_t *extra)
{
    (void)f; (void)at; (void)out; (void)extra;
    return ESP_ERR_NOT_FOUND;
}

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t b[4096];
static size_t n, tag_at;
static uint32_t count;

static void p32(uint32_t v) { for (int i = 0; i < 4; i++) b[n++] = (uint8_t)(v >> (8 * i)); }
static void item(const char *key, const void *v, size_t len, uint32_t flags)
{
    p32((uint32_t)len); p32(flags);
    memcpy(b + n, key, strlen(key) + 1); n += strlen(key) + 1;
    memcpy(b + n, v, len); n += len;
    count++;
}
static void text(const char *key, const char *v) { item(key, v, strlen(v), 0); }
static void start(const char *magic) { memset(b, 0, sizeof(b)); memcpy(b, magic, 4); n = tag_at = 64; count = 0; }
static void footer(void)
{
    const uint32_t size = (uint32_t)(n - tag_at) + 32;
    memcpy(b + n, "APETAGEX", 8); n += 8;
    p32(2000); p32(size); p32(count); p32(0); p32(0); p32(0);
}
static esp_err_t read_it(id3_tags_t *t, tag_extra_t *x, uint8_t **art, size_t *al)
{
    FILE *f = fmemopen(b, n, "rb");
    if (!f) abort();
    const esp_err_t e = covertag_read_tags_ext(f, STORAGE_IO_PLAYBACK, t, x);
    covertag_extract_art(f, STORAGE_IO_PLAYBACK, art, al);
    fclose(f);
    return e;
}

int main(void)
{
    id3_tags_t t;
    tag_extra_t x;
    uint8_t *art = NULL;
    size_t al = 0;

    start("wvpk");
    text("Title", "日本の歌");
    text("ARTIST", "One");
    text("artist", "not a second one");
    text("Album", "An Album");
    text("Year", "1999");
    text("Track", "3/12");
    text("Disc", "1");
    text("Genre", "(17)");
    text("Album Artist", "Various");
    text("A name that is a good deal longer than forty bytes are", "x");
    item("Cover Art (Back)", "b.jpg\0BACK", 10, 2);
    item("Cover Art (Front)", "f.jpg\0FRONT", 11, 2);
    text("Comment", "last");
    footer();
    CHECK(read_it(&t, &x, &art, &al) == ESP_OK, "not read");
    CHECK(!strcmp(t.title, "日本の歌") && !strcmp(t.artist, "One") && !strcmp(t.album, "An Album"),
          "'%s' '%s' '%s'", t.title, t.artist, t.album);
    CHECK(!strcmp(x.date, "1999") && !strcmp(x.track, "3/12") && !strcmp(x.disc, "1") &&
          !strcmp(x.genre, "Rock") && !strcmp(x.albumartist, "Various"),
          "'%s' '%s' '%s' '%s' '%s'", x.date, x.track, x.disc, x.genre, x.albumartist);
    CHECK(art && al == 5 && !memcmp(art, "FRONT", 5), "the picture, %zu bytes", al);
    free(art);

    memcpy(b + n, "TAG", 3); n += 128;          /* an ID3v1 tag after it */
    CHECK(read_it(&t, NULL, &art, &al) == ESP_OK && !strcmp(t.artist, "One") && art, "with an ID3v1 after");
    free(art);
    n -= 128;

    const size_t whole = n;                     /* any byte changed */
    for (size_t i = tag_at; i < whole; i++) {
        for (int v = 0; v < 3; v++) {
            const uint8_t was = b[i];
            b[i] = v == 0 ? 0xFF : v == 1 ? 0 : (uint8_t)(was ^ 0x80);
            read_it(&t, &x, &art, &al);
            free(art);
            b[i] = was;
        }
    }

    start("MAC ");
    CHECK(read_it(&t, NULL, &art, &al) == ESP_ERR_NOT_FOUND && !art && !t.title[0], "tags of none");

    FILE *f = fopen("../test_audio_files/56 ape-apev2-tag.ape", "rb");
    CHECK(f && covertag_read_tags(f, STORAGE_IO_PLAYBACK, &t) == ESP_OK && !strcmp(t.title, "ape-apev2-tag") &&
          !strcmp(t.artist, "Defeatist test files"), "file 56: '%s'", t.title);
    if (f) fclose(f);

    printf("%s: %d checks, %d failures\n", failures ? "FAILURES" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
