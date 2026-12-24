/*
 * mp4tracktest.c -- which audio track of an MP4 is read, when it has
 * several (10004), and what audiotrack.h calls them.
 *
 * File 57 is a picture, an AC-3 track, a commentary, Japanese and
 * English. It is copied and one byte changed for the other cases: a
 * track that is enabled, encrypted, or whose tables do not add up.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../main/mp4seek.c"

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len,
                        storage_io_class_t cls)
{
    (void)cls;
    return fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

size_t storage_io_fread(void *dst, size_t len, FILE *f, storage_io_class_t cls)
{
    (void)cls;
    return fread(dst, 1, len, f);
}

static int checks, failures;

#define CHECK(cond, ...) do {                           \
    checks++;                                           \
    if (!(cond)) {                                      \
        failures++;                                     \
        printf("  FAIL %s:%d: ", __FILE__, __LINE__);   \
        printf(__VA_ARGS__);                            \
        printf("\n");                                   \
    }                                                   \
} while (0)

static uint8_t *s_file, *s_copy;
static size_t s_len;

/* The nth `type` in the file's bytes, past the picture's: from its name. */
static uint8_t *box(const char *type, int nth)
{
    for (size_t i = 0; i + 4 < s_len; i++) {
        if (!memcmp(s_copy + i, type, 4) && nth-- == 0) return s_copy + i;
    }
    abort();
}

static bool probe(mp4_t *m, uint32_t want)
{
    FILE *f = fmemopen(s_copy, s_len, "rb");
    if (!f) abort();
    const bool ok = mp4_probe_track(f, m, want);
    fclose(f);
    return ok;
}

static void fresh(void) { memcpy(s_copy, s_file, s_len); }

int main(void)
{
    FILE *f = fopen("../test_audio_files/57 mp4-film-tracks.mp4", "rb");
    if (!f) { printf("file 57 not found\n"); return 1; }
    fseek(f, 0, SEEK_END);
    s_len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    s_file = malloc(s_len);
    s_copy = malloc(s_len);
    if (!s_file || !s_copy || fread(s_file, 1, s_len, f) != s_len) return 1;
    fclose(f);

    mp4_t m;
    fresh();
    CHECK(probe(&m, 0), "57 did not probe");
    CHECK(m.track_id == 4 && m.auto_id == 4, "track %u, auto %u", m.track_id, m.auto_id);
    CHECK(m.n_tracks == 3 && m.tracks[0].id == 3 && m.tracks[1].id == 4 &&
          m.tracks[2].id == 5, "%d tracks", m.n_tracks);
    CHECK(!m.tracks[1].name[0], "a name nobody gave: '%s'", m.tracks[1].name);
    CHECK(m.tracks[0].aside && !m.tracks[1].aside && !m.tracks[2].aside, "asides");
    CHECK(!strcmp(m.tracks[1].lang, "jpn") && !strcmp(m.tracks[2].lang, "eng"), "languages");
    CHECK(!strcmp(m.tracks[0].name, "Director's commentary"), "name '%s'", m.tracks[0].name);
    CHECK(m.tracks[1].channels == 2 && mp4_duration_sec(&m) == 10, "shape");
    mp4_free(&m);

    for (uint32_t id = 3; id <= 5; id++) {
        CHECK(probe(&m, id) && m.track_id == id && m.auto_id == 4, "asked for %u, got %u", id, m.track_id);
        mp4_free(&m);
    }
    /* One that is not audio, cannot be read, or is not there. */
    const uint32_t no[] = { 1, 2, 99 };
    for (int i = 0; i < 3; i++) {
        CHECK(probe(&m, no[i]) && m.track_id == 4, "asked for %u, got %u", no[i], m.track_id);
        mp4_free(&m);
    }

    box("tkhd", 4)[7] |= 1;             /* the English one is enabled */
    CHECK(probe(&m, 0) && m.track_id == 5, "enabled: %u", m.track_id);
    mp4_free(&m);
    fresh();
    box("tkhd", 2)[7] |= 1;             /* the commentary is: still not it */
    CHECK(probe(&m, 0) && m.track_id == 4, "enabled commentary: %u", m.track_id);
    mp4_free(&m);

    /* A title in a `name` box, over the handler's; and an aside only by
     * what it is called. The `kind` box is made into one. */
    fresh();
    uint8_t *kind = box("kind", 0);
    memcpy(kind, "name", 4);
    memset(kind + 4, 0, be32(kind - 4) - 8);
    CHECK(probe(&m, 0) && m.tracks[0].aside && !strcmp(m.tracks[0].name, "Director's commentary"),
          "an empty name: '%s'", m.tracks[0].name);
    mp4_free(&m);
    strcpy((char *)kind + 4, "Stereo");
    CHECK(probe(&m, 0) && !m.tracks[0].aside && !strcmp(m.tracks[0].name, "Stereo") && m.track_id == 3,
          "renamed: '%s'", m.tracks[0].name);
    mp4_free(&m);

    fresh();                            /* the Japanese one's sizes are nonsense */
    memset(box("stsz", 3) + 12, 0xFF, 4);
    CHECK(probe(&m, 0) && m.track_id == 5, "bad tables: %u", m.track_id);
    mp4_free(&m);
    CHECK(probe(&m, 4) && m.track_id == 5, "bad tables, asked for: %u", m.track_id);
    mp4_free(&m);

    fresh();                            /* only the encrypted one is left */
    memcpy(box("ac-3", 0), "enca", 4);
    for (int i = 0; i < 3; i++) memcpy(box("mp4a", 0), "enca", 4);
    CHECK(!probe(&m, 0) && m.encrypted, "encrypted, and not said");

    fresh();                            /* nothing here reads any of them */
    for (int i = 0; i < 3; i++) memcpy(box("mp4a", 0), "ac-4", 4);
    CHECK(!probe(&m, 0) && !m.encrypted, "read, or said to be encrypted");

    /* Any length it is cut to: no crash, under ASan. */
    fresh();
    const size_t whole = s_len;
    const size_t moov = (size_t)(box("moov", 0) - s_copy);
    for (size_t n = moov; n < whole; n += 7) {
        s_len = n;
        if (probe(&m, 5)) mp4_free(&m);
    }
    s_len = whole;
    /* And any byte of the index changed. */
    for (size_t n = moov; n < whole; n += 3) {
        const uint8_t was = s_copy[n];
        s_copy[n] = (uint8_t)(was ^ 0xFF);
        if (probe(&m, 0)) mp4_free(&m);
        s_copy[n] = was;
    }

    char s[AUDIOTRACK_LABEL_MAX];
    audiotrack_t t[4] = {
        { .id = 1, .lang = "jpn" }, { .id = 2, .lang = "eng" },
        { .id = 3, .lang = "eng", .name = "Commentary" }, { .id = 4 },
    };
    static const char *const want[] = { "日本語", "English", "English, Commentary", "4" };
    for (int i = 0; i < 4; i++) {
        audiotrack_label(t, 4, i, s, sizeof(s));
        CHECK(!strcmp(s, want[i]), "'%s', not '%s'", s, want[i]);
    }
    strcpy(t[0].lang, "eng");
    audiotrack_label(t, 4, 1, s, sizeof(s));
    CHECK(!strcmp(s, "2 English"), "two alike: '%s'", s);
    strcpy(t[0].lang, "xho");
    audiotrack_label(t, 4, 0, s, sizeof(s));
    CHECK(!strcmp(s, "xho"), "no name for it: '%s'", s);
    strcpy(t[0].lang, "chi");
    audiotrack_label(t, 4, 0, s, 6);    /* room for one letter and a half */
    CHECK(!strcmp(s, "中"), "cut: '%s'", s);

    free(s_file);
    free(s_copy);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
