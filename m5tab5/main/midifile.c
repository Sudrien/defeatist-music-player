/*
 * midifile.c -- see midifile.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "midifile.h"

static const char *TAG = "tab5_midi";

typedef struct {
    const uint8_t *start, *end;
    const uint8_t *p;
    uint64_t tick;          /* of the event at p */
    uint8_t  running;       /* the status an event without one has; 0 none */
    bool     done;
} track_t;

struct midifile {
    uint8_t *data;
    size_t   len;
    int      n;
    uint64_t div;           /* ticks in a quarter, or in a second */
    uint32_t tempo0;        /* us a quarter to begin with */
    bool     smpte;         /* a tick is a fixed time */
    uint16_t left_out;      /* channels, a bit each: see twice() */
    /* Time is counted in us * div, which a tempo multiplies exactly. */
    uint32_t tempo;
    uint64_t tick;
    uint64_t units;
    uint64_t end_us;
    track_t  t[];
};

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* A variable-length number, four bytes at most. */
static bool number(const uint8_t **p, const uint8_t *end, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        const uint8_t c = *(*p)++;
        v = v << 7 | (c & 0x7F);
        if (!(c & 0x80)) {
            *out = v;
            return true;
        }
    }
    return false;
}

/* The time before the event at p, which is then past it. */
static void step(track_t *t)
{
    uint32_t dt;
    if (t->p >= t->end || !number(&t->p, t->end, &dt)) t->done = true;
    else t->tick += dt;
}

void midifile_rewind(midifile_t *m)
{
    for (int i = 0; i < m->n; i++) {
        track_t *t = &m->t[i];
        t->p = t->start;
        t->tick = 0;
        t->running = 0;
        t->done = false;
        step(t);
    }
    m->tempo = m->tempo0;
    m->tick = 0;
    m->units = 0;
}

/* One event of a track, anything at all, with p left after the time that
 * follows it. False if the track is over, or damaged from here. */
static bool take(track_t *t, midi_event_t *ev, uint8_t *meta, const uint8_t **body, uint32_t *len)
{
    *meta = 0xFF;
    if (t->p >= t->end) goto over;
    uint8_t s = *t->p;
    if (s & 0x80) t->p++;
    else if (!(s = t->running)) goto over;

    ev->status = s;
    ev->a = ev->b = 0;
    ev->sysex = NULL;
    ev->sysex_len = 0;
    *body = NULL;
    *len = 0;
    if (s < 0xF0) {
        t->running = s;
        const int n = (s & 0xE0) == 0xC0 ? 1 : 2;       /* 0xC0 and 0xD0 */
        if (t->end - t->p < n) goto over;
        ev->a = t->p[0] & 0x7F;
        if (n == 2) ev->b = t->p[1] & 0x7F;
        t->p += n;
    } else if (s == 0xFF || s == 0xF0 || s == 0xF7) {
        if (s == 0xFF) {
            if (t->p >= t->end) goto over;
            *meta = *t->p++;
        } else {
            t->running = 0;
        }
        if (!number(&t->p, t->end, len) || *len > (size_t)(t->end - t->p)) goto over;
        *body = t->p;
        t->p += *len;
        if (s == 0xFF && *meta == 0x2F) goto over;      /* the track's end */
        if (s == 0xF0) {
            ev->sysex = *body;
            ev->sysex_len = *len;
        }
    } else {
        goto over;                      /* not in a file */
    }
    step(t);
    return true;
over:
    t->done = true;
    return false;
}

bool midifile_next(midifile_t *m, midi_event_t *ev)
{
    for (;;) {
        track_t *t = NULL;
        for (int i = 0; i < m->n; i++) {
            if (!m->t[i].done && (!t || m->t[i].tick < t->tick)) t = &m->t[i];
        }
        if (!t) return false;
        const uint64_t dt = t->tick - m->tick;
        /* The most a tick can be is 2^24 us: this many of any are too many. */
        if (dt > (1ull << 38)) return false;
        m->tick = t->tick;
        m->units += dt * m->tempo;
        ev->us = m->units / m->div;
        if (ev->us > MIDI_SEC_MAX * 1000000ull) return false;

        uint8_t meta;
        const uint8_t *body;
        uint32_t len;
        if (!take(t, ev, &meta, &body, &len)) continue;
        if (meta == 0x51 && ev->status == 0xFF && len >= 3 && !m->smpte) {
            const uint32_t v = (uint32_t)body[0] << 16 | (uint32_t)body[1] << 8 | body[2];
            if (v) m->tempo = v;
        }
        if (ev->status < 0xF0 && m->left_out >> (ev->status & 15) & 1) continue;
        if (ev->status <= 0xF0) return true;
    }
}

/* Notes that start together: how many on 13 to 15 and on 16, and on which. */
typedef struct {
    uint64_t us;
    int      part, drums;
    uint32_t on;
} together_t;

typedef struct {
    int part, part_with, drums, drums_with;
    uint32_t on;
} pairs_t;

static void together_add(pairs_t *p, const together_t *g)
{
    p->part += g->part;
    p->drums += g->drums;
    if (g->on & 0x1FF) p->part_with += g->part;         /* 1 to 9 */
    if (g->on & 0x200) p->drums_with += g->drums;       /* 10 */
    p->on |= g->on;
}

/*
 * Whether the piece is in it twice. Windows 3's files had an arrangement on
 * channels 1 to 10 for good synths, and on 13 to 16, its drums on 16, a simpler
 * one of the same for FM cards. Its MIDI Mapper let one of them through. Nothing
 * in a file says so: it has nothing on 11 and 12, and what is on 13 to 16 starts
 * with what the rest has.
 */
static bool twice(const pairs_t *p)
{
    return !(p->on & 0xC00) && p->part >= 16 && p->drums >= 16 &&
           p->part_with * 10 >= p->part * 8 && p->drums_with * 10 >= p->drums * 8;
}

midifile_t *midifile_load(FILE *f, storage_io_class_t cls, esp_err_t *err)
{
    uint8_t *data = NULL;
    midifile_t *m = NULL;
    *err = ESP_ERR_NOT_SUPPORTED;
    if (fseek(f, 0, SEEK_END) != 0) return NULL;
    const long len = ftell(f);
    if (len < 14 + 8 || len > MIDI_FILE_MAX) return NULL;

    uint8_t h[14];
    if (!storage_io_read_at(f, 0, h, sizeof(h), cls) || memcmp(h, "MThd", 4) != 0) return NULL;
    const uint32_t hlen = be32(h + 4);
    const int format = h[8] << 8 | h[9];
    if (hlen < 6 || hlen > (uint32_t)len - 8 || format > 2) return NULL;

    data = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        *err = ESP_ERR_NO_MEM;
        return NULL;
    }
    if (!storage_io_read_at(f, 0, data, (size_t)len, cls)) {
        *err = ESP_FAIL;
        goto fail;
    }

    /* The tracks there are, not as many as the header says. Of format 2, which
     * is several pieces in one file, the first. */
    const uint8_t *const end = data + len;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        const uint8_t *p = data + 8 + hlen;
        int k = 0;
        while (end - p >= 8 && k < (format == 2 ? 1 : MIDI_TRACKS_MAX)) {
            uint32_t sz = be32(p + 4);
            const bool track = memcmp(p, "MTrk", 4) == 0;
            p += 8;
            if (sz > (uint32_t)(end - p)) sz = (uint32_t)(end - p);
            if (track) {
                if (pass) {
                    m->t[k].start = p;
                    m->t[k].end = p + sz;
                }
                k++;
            }
            p += sz;
        }
        if (!pass) {
            if (!(n = k)) goto fail;
            m = heap_caps_calloc(1, sizeof(*m) + (size_t)n * sizeof(m->t[0]), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!m) {
                *err = ESP_ERR_NO_MEM;
                goto fail;
            }
        }
    }
    m->data = data;
    m->len = (size_t)len;
    m->n = n;
    m->tempo0 = 500000;
    if (h[12] & 0x80) {
        /* Frames a second, as a negative number, and ticks in one. 29 is
         * television's 30000/1001. */
        const int fps = 256 - h[12];
        m->smpte = true;
        m->div = (uint64_t)(fps == 29 ? 30 : fps) * h[13];
        m->tempo0 = fps == 29 ? 1001000 : 1000000;
    } else {
        m->div = (uint64_t)(h[12] << 8 | h[13]);
    }
    if (!m->div) goto fail;

    midifile_rewind(m);
    for (;;) {
        midi_event_t ev;
        together_t g = { 0 };
        pairs_t pairs = { 0 };
        m->end_us = 0;
        while (midifile_next(m, &ev)) {
            if (ev.status >= 0xA0) continue;
            m->end_us = ev.us;                          /* notes, on and off */
            if (ev.status < 0x90 || !ev.b) continue;
            if (ev.us != g.us) {
                together_add(&pairs, &g);
                g = (together_t){ .us = ev.us };
            }
            const int ch = ev.status & 15;
            g.on |= 1u << ch;
            if (ch == 15) g.drums++;
            else if (ch >= 12) g.part++;
        }
        together_add(&pairs, &g);
        if (m->left_out || !twice(&pairs)) break;
        m->left_out = 0xF000;
        ESP_LOGI(TAG, "arranged twice: channels 13 to 16 are left out");
        midifile_rewind(m);
    }
    if (!m->end_us) goto fail;                          /* there are none */
    midifile_rewind(m);
    *err = ESP_OK;
    return m;

fail:
    heap_caps_free(m);
    heap_caps_free(data);
    return NULL;
}

void midifile_free(midifile_t *m)
{
    if (!m) return;
    heap_caps_free(m->data);
    heap_caps_free(m);
}

uint64_t midifile_end_us(const midifile_t *m) { return m->end_us; }
int midifile_tracks(const midifile_t *m) { return m->n; }

/* ------------------------------------------------------------------ */
/* Names                                                               */
/* ------------------------------------------------------------------ */

static size_t utf8_len(const uint8_t *s, size_t n)
{
    const int k = s[0] < 0x80 ? 1 : s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3
                : s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : 0;
    if (!k || (size_t)k > n) return 0;
    for (int i = 1; i < k; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    return (size_t)k;
}

/*
 * The format does not say what its text is in. UTF-8 if it can be, else
 * Latin-1; but a byte from 0x80 to 0x9F is nothing in Latin-1 and common in
 * Shift-JIS, and then it is left out rather than shown as something else.
 */
static void text(const uint8_t *s, size_t n, char *out, size_t cap)
{
    out[0] = 0;
    while (n && (s[0] <= ' ')) s++, n--;
    while (n && (s[n - 1] <= ' ')) n--;
    bool utf8 = true;
    for (size_t i = 0, k; i < n && utf8; i += k) {
        k = utf8_len(s + i, n - i);
        if (!k) utf8 = false;
    }
    for (size_t i = 0; i < n && !utf8; i++) if (s[i] >= 0x80 && s[i] < 0xA0) return;
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        if (utf8) {
            const size_t k = utf8_len(s + i, n - i);
            if (o + k >= cap) break;
            if (s[i] < ' ') out[o++] = ' ';
            else for (size_t j = 0; j < k; j++) out[o++] = (char)s[i + j];
            i += k;
        } else {
            const uint8_t c = s[i++];
            if (o + (c < 0x80 ? 1 : 2) >= cap) break;
            if (c < 0x80) out[o++] = c < ' ' ? ' ' : (char)c;
            else {
                out[o++] = (char)(0xC0 | c >> 6);
                out[o++] = (char)(0x80 | (c & 0x3F));
            }
        }
    }
    out[o] = 0;
}

/* What sequencers call a first track nobody named. */
static bool no_name(const char *s)
{
    static const char *const words[] = { "untitled", "conductor", "conductor track", "tempo", "tempo track",
                                         "tempo map", "control track", "master track", "master", "meta",
                                         "track 0", "track 1", "track0", "track1", "midi", "song" };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) if (!strcasecmp(s, words[i])) return true;
    return !s[0];
}

void midifile_names(const midifile_t *m, char *title, size_t title_len, char *artist, size_t artist_len)
{
    if (title_len) title[0] = 0;
    if (artist_len) artist[0] = 0;
    if (!title_len || !artist_len) return;

    /* Karaoke: "@T" twice in one of the first tracks, the title and then who. */
    char name[128] = "";
    int at = 0;
    for (int i = 0; i < m->n && i < 4 && at < 2; i++) {
        track_t t = { .start = m->t[i].start, .p = m->t[i].start, .end = m->t[i].end };
        step(&t);
        midi_event_t ev;
        uint8_t meta;
        const uint8_t *body;
        uint32_t len;
        for (int k = 0; k < 200 && !t.done && t.tick < 1u << 20 && take(&t, &ev, &meta, &body, &len); k++) {
            if (ev.status != 0xFF || !len) continue;
            if (meta == 3 && i == 0 && !name[0]) text(body, len, name, sizeof(name));
            if (meta == 1 && len > 2 && body[0] == '@' && body[1] == 'T' && at < 2) {
                if (at++ == 0) text(body + 2, len - 2, title, title_len);
                else text(body + 2, len - 2, artist, artist_len);
            }
        }
    }
    if (!title[0] && !no_name(name)) text((const uint8_t *)name, strlen(name), title, title_len);
}
