/*
 * midiplay.c -- see midiplay.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>

#include "esp_heap_caps.h"

#include "fmsynth.h"
#include "midifile.h"
#include "midiplay.h"

#define N       FMSYNTH_BLOCK
#define FADE    (FMSYNTH_RATE / 2)      /* the end of the tail */

struct midiplay {
    midifile_t  *m;
    fmsynth_t   *s;
    midi_event_t next;
    uint64_t     next_at;               /* its block */
    bool         more;                  /* there is one */
    bool         let_go;
    uint64_t     at, end, last;         /* blocks: here, the end, the last note */
    int          most;
};

static uint64_t block_of(uint64_t us) { return us * (FMSYNTH_RATE / 100) / (10000ull * N); }

static uint64_t blocks_of_file(const midifile_t *m)
{
    return block_of(midifile_end_us(m) + MIDIPLAY_TAIL_MS * 1000ull) + 1;
}

static void fetch(midiplay_t *p)
{
    p->more = midifile_next(p->m, &p->next);
    if (p->more) p->next_at = block_of(p->next.us);
}

static void start(midiplay_t *p)
{
    midifile_rewind(p->m);
    fmsynth_reset(p->s);
    p->at = 0;
    p->let_go = false;
    fetch(p);
}

/* What happens at the block it is at. After the last note every key is let
 * go, whatever the file forgot, and what comes later is not a note. */
static void events(midiplay_t *p)
{
    while (p->more && p->next_at <= p->at) {
        fmsynth_event(p->s, &p->next);
        fetch(p);
    }
    if (!p->let_go && p->at >= p->last) {
        fmsynth_release(p->s);
        p->let_go = true;
    }
}

/* How long nothing happens, up to `most`. */
static uint64_t quiet(const midiplay_t *p, uint64_t most)
{
    uint64_t n = most;
    if (p->more && p->next_at - p->at < n) n = p->next_at - p->at;
    if (!p->let_go && p->last - p->at < n) n = p->last - p->at;
    return n;
}

midiplay_t *midiplay_open(FILE *f, storage_io_class_t cls, int voices, esp_err_t *err)
{
    midiplay_t *p = heap_caps_calloc(1, sizeof(*p), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    *err = ESP_ERR_NO_MEM;
    if (!p) return NULL;
    p->m = midifile_load(f, cls, err);
    if (p->m) {
        p->s = fmsynth_open(voices);
        if (!p->s) *err = ESP_ERR_NO_MEM;
    }
    if (!p->s) {
        midiplay_close(p);
        return NULL;
    }
    p->last = block_of(midifile_end_us(p->m)) + 1;
    p->end = blocks_of_file(p->m);
    start(p);
    return p;
}

void midiplay_close(midiplay_t *p)
{
    if (!p) return;
    if (p->s) fmsynth_close(p->s);
    midifile_free(p->m);
    heap_caps_free(p);
}

int midiplay_read(midiplay_t *p, int16_t *out, int max)
{
    int done = 0;
    while (max - done >= N && p->at < p->end) {
        events(p);
        uint64_t n = (uint64_t)((max - done) / N);
        if (n > p->end - p->at) n = p->end - p->at;
        n = quiet(p, n);
        int16_t *const o = out + 2 * done;
        fmsynth_render(p->s, o, (int)n);
        const int voices = fmsynth_active(p->s);
        if (voices > p->most) p->most = voices;
        const int frames = (int)n * N;
        const uint64_t left = (p->end - p->at) * N;         /* from o[0] */
        for (int i = left > FADE ? (left - FADE < (uint64_t)frames ? (int)(left - FADE) : frames) : 0; i < frames; i++) {
            const int32_t k = (int32_t)(left - (uint64_t)i);
            o[2 * i] = (int16_t)(o[2 * i] * k / FADE);
            o[2 * i + 1] = (int16_t)(o[2 * i + 1] * k / FADE);
        }
        p->at += n;
        done += frames;
    }
    return done;
}

uint64_t midiplay_seek(midiplay_t *p, uint64_t frame)
{
    uint64_t to = frame / N;
    if (to >= p->end) to = p->end - 1;
    if (to < p->at) start(p);
    while (p->at < to) {
        events(p);
        const uint64_t n = quiet(p, to - p->at);
        fmsynth_skip(p->s, (uint32_t)n);
        p->at += n;
    }
    return p->at * N;
}

uint64_t midiplay_frames(const midiplay_t *p) { return p->end * N; }
int midiplay_tracks(const midiplay_t *p) { return midifile_tracks(p->m); }
bool midiplay_twice(const midiplay_t *p) { return midifile_twice(p->m); }

void midiplay_voices(const midiplay_t *p, int *most, uint32_t *cut)
{
    *most = p->most;
    *cut = fmsynth_stolen(p->s);
}

uint32_t midiplay_probe_ms(FILE *f, storage_io_class_t cls)
{
    esp_err_t err;
    midifile_t *m = midifile_load(f, cls, &err);
    if (!m) return 0;
    const uint32_t ms = (uint32_t)(blocks_of_file(m) * N * 1000 / FMSYNTH_RATE);
    midifile_free(m);
    return ms;
}
