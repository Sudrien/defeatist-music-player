/*
 * id3chap.c -- see id3chap.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "id3chap.h"
#include "storage_io.h"

static const char *TAG = "tab5_chap";

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
}

static bool read_at(FILE *f, long at, void *b, size_t n)
{
    return storage_io_read_at(f, at, b, n, STORAGE_IO_PLAYBACK);
}

/* Here from id3tag.c in 10016, unchanged: this and id3_text_to_utf8(). */
/*
 * Append one codepoint to a UTF-8 buffer, if it fits whole.
 *
 * "If it fits whole" is the point: a 3 byte character with 2 bytes of
 * room left has to be dropped rather than half-written, or the tag ends
 * in a truncated sequence and gfx.c draws a replacement box for it. The
 * old code could not have this bug because every character was one byte.
 *
 * Returns the number of bytes written, 0 if it did not fit.
 */
static size_t utf8_put(char *out, size_t o, size_t out_len, uint32_t cp)
{
    /* Anything past the BMP is outside the font's subset by a wide
     * margin -- emoji in a TIT2 frame, usually -- so it becomes U+FFFD
     * here rather than costing four bytes to render as a box anyway. */
    if (cp > 0xFFFF) cp = 0xFFFD;

    size_t n = (cp < 0x80) ? 1 : (cp < 0x800) ? 2 : 3;
    if (o + n + 1 > out_len) return 0;

    if (n == 1) {
        out[o] = (char)cp;
    } else if (n == 2) {
        out[o]     = (char)(0xC0 | (cp >> 6));
        out[o + 1] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[o]     = (char)(0xE0 | (cp >> 12));
        out[o + 1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[o + 2] = (char)(0x80 | (cp & 0x3F));
    }
    return n;
}

/*
 * Copy an ID3 text frame body into a UTF-8 buffer.
 *
 * The first byte is the encoding: 0 latin1, 1 UTF-16 with BOM, 2 UTF-16BE,
 * 3 UTF-8. This used to flatten all four to ASCII and replace everything
 * above 0x7F with '?', because the font was ASCII. The font is now
 * ark12, which has Latin-1 Supplement and Latin Extended-A, so the
 * flattening is gone and each encoding is converted properly instead.
 *
 * Note that encoding 0 is Latin-1, not ASCII and not UTF-8: byte 0xE9 in
 * a v2.3 frame means 'é' and has to be widened to two bytes, not copied.
 * Getting this backwards is the classic ID3 mojibake, and it is silent --
 * the tag looks fine to anything that also gets it backwards.
 *
 * Surrogate pairs in UTF-16 are decoded rather than dropped so that a
 * tag containing an emoji yields one replacement box rather than two.
 */
void id3_text_to_utf8(const uint8_t *body, size_t len, char *out, size_t out_len)
{
    if (len < 1 || out_len < 1) { if (out_len) out[0] = 0; return; }

    const uint8_t enc = body[0];
    size_t i = 1, o = 0;

    if (enc == 1 || enc == 2) {
        bool le = (enc == 1);
        if (enc == 1 && i + 1 < len) {
            if (body[i] == 0xFF && body[i + 1] == 0xFE) { le = true;  i += 2; }
            else if (body[i] == 0xFE && body[i + 1] == 0xFF) { le = false; i += 2; }
        }
        for (; i + 1 < len; i += 2) {
            uint32_t u = le ? ((uint32_t)body[i + 1] << 8 | body[i])
                            : ((uint32_t)body[i] << 8 | body[i + 1]);
            if (u == 0) break;

            if (u >= 0xD800 && u <= 0xDBFF && i + 3 < len) {
                const uint32_t lo = le ? ((uint32_t)body[i + 3] << 8 | body[i + 2])
                                       : ((uint32_t)body[i + 2] << 8 | body[i + 3]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            if (u >= 0xD800 && u <= 0xDFFF) u = 0xFFFD;  /* unpaired */
            if (u < 0x20) continue;                      /* control codes */

            const size_t n = utf8_put(out, o, out_len, u);
            if (!n) break;
            o += n;
        }
    } else if (enc == 3) {
        /* Already UTF-8. Copied through rather than decoded and
         * re-encoded, but stopped at a character boundary: a byte-wise
         * memcpy into a 64 byte field is how the last character of a
         * long title becomes a box. */
        for (; i < len; ) {
            const uint8_t b = body[i];
            if (b == 0) break;
            size_t n = (b < 0x80) ? 1 : ((b & 0xE0) == 0xC0) ? 2
                     : ((b & 0xF0) == 0xE0) ? 3 : ((b & 0xF8) == 0xF0) ? 4 : 1;
            if (i + n > len) break;
            if (o + n + 1 > out_len) break;
            memcpy(&out[o], &body[i], n);
            o += n;
            i += n;
        }
    } else {
        /* Latin-1. Every byte is its own codepoint, by definition. */
        for (; i < len; i++) {
            const uint8_t c = body[i];
            if (c == 0) break;
            if (c < 0x20) continue;
            const size_t n = utf8_put(out, o, out_len, c);
            if (!n) break;
            o += n;
        }
    }
    out[o] = 0;
}

/* In order of time, whatever order the tag has. Of two at one time, the one
 * with a title. */
static void chapter_put(chapters_t *t, uint32_t ms, const char *title)
{
    int at = t->n;
    while (at > 0 && t->c[at - 1].ms > ms) at--;
    if (at > 0 && t->c[at - 1].ms == ms) {
        chapter_t *c = &t->c[at - 1];
        if (!c->title[0]) strcpy(c->title, title);
        return;
    }
    if (t->n >= CHAPTERS_MAX) return;
    memmove(&t->c[at + 1], &t->c[at], (size_t)(t->n - at) * sizeof(t->c[0]));
    t->c[at].ms = ms;
    strcpy(t->c[at].title, title);
    t->n++;
}

/*
 * One CHAP frame, `at` to `end`: a name of its own ending in 0, the start and
 * the end in ms, both again as places in the file, and then frames as the tag
 * has them. TIT2 is the title. An APIC, a picture for the chapter, is stepped
 * over and not read.
 */
static void read_chap(FILE *f, long at, long end, int ver, chapters_t *t)
{
    uint8_t b[256];
    const size_t want = (size_t)(end - at) < sizeof(b) ? (size_t)(end - at) : sizeof(b);
    if (!read_at(f, at, b, want)) return;
    const uint8_t *z = memchr(b, 0, want);
    if (!z) return;
    const size_t id = (size_t)(z - b) + 1;
    if (id + 16 > want) return;
    const uint32_t ms = be32(b + id);
    if (ms > INT32_MAX) return;                 /* all ones: not said */

    char title[CHAPTER_TITLE_MAX] = "";
    at += (long)id + 16;
    while (end - at > 10 && !title[0]) {
        uint8_t h[10];
        if (!read_at(f, at, h, 10) || !h[0]) break;
        const uint32_t n = ver >= 4 ? syncsafe32(h + 4) : be32(h + 4);
        at += 10;
        if (!n || n > (uint32_t)(end - at)) break;
        if (!memcmp(h, "TIT2", 4)) {
            const size_t k = n < sizeof(b) ? n : sizeof(b);
            if (!read_at(f, at, b, k)) break;
            id3_text_to_utf8(b, k, title, sizeof(title));
        }
        at += (long)n;
    }
    chapter_put(t, ms, title);
}

chapters_t *id3_chapters(FILE *f)
{
    uint8_t h[10];
    if (!f || !read_at(f, 0, h, 10) || memcmp(h, "ID3", 3) != 0) return NULL;
    const int ver = h[3];
    if (ver < 3 || ver > 4) return NULL;        /* CHAP came with v2.3 */
    const long end = 10 + (long)syncsafe32(h + 6);
    long at = 10;
    if (h[5] & 0x40) {                          /* as id3tag.c skips it */
        uint8_t x[4];
        if (!read_at(f, at, x, 4)) return NULL;
        const uint32_t n = ver >= 4 ? syncsafe32(x) : be32(x);
        if (n > (uint32_t)end) return NULL;
        at += (long)n + (ver >= 4 ? 0 : 4);
    }

    chapters_t *t = NULL;
    while (end - at > 10) {
        if (!read_at(f, at, h, 10) || !h[0]) break;
        const uint32_t n = ver >= 4 ? syncsafe32(h + 4) : be32(h + 4);
        at += 10;
        if (!n || n > (uint32_t)(end - at)) break;
        if (!memcmp(h, "CHAP", 4)) {
            if (!t) {                           /* most files have none */
                t = heap_caps_malloc(sizeof(*t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!t) return NULL;
                t->n = 0;
            }
            read_chap(f, at, at + (long)n, ver, t);
        }
        at += (long)n;
    }
    if (!t) return NULL;

    /* One with no title, among others that have one, is a change of picture:
     * podcasts put those in, and no player lists them. */
    int titled = 0, k = 0;
    for (int i = 0; i < t->n; i++) titled += t->c[i].title[0] != 0;
    for (int i = 0; titled && i < t->n; i++) {
        if (t->c[i].title[0]) t->c[k++] = t->c[i];
    }
    if (titled) t->n = k;
    if (t->n < 2) {
        free(t);
        return NULL;
    }
    ESP_LOGI(TAG, "%d chapters", t->n);
    return t;
}
