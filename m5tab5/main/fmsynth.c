/*
 * fmsynth.c -- see fmsynth.h.
 *
 * What is slow, envelopes and tremolo, is worked out once a block, and a level
 * goes in a straight line from one block to the next. A frame of a voice is
 * then two table lookups and a few multiplications, all on integers.
 *
 * Levels are the chip's: attenuation in steps of 0.1875 dB, 511 being nothing.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "fmbank.h"
#include "fmsynth.h"

#define N           FMSYNTH_BLOCK
#define QUIET       511.0f
#define CHIP_HZ     49716.0f        /* the chip's own rate, which its times are in */
/* 66 dB down, a note that dies away has: its voice is worth more to another. */
#define UNHEARD     352.0f
/* And this far under the loudest there is, 45 dB, whatever its own level. */
#define UNDER       240.0f
/* Cut from less than 24 dB under it, one is missed. */
#define HEARD       128.0f
/* How soon that is forgotten: 40 dB in a second. */
#define FORGET      (213.0f * N / FMSYNTH_RATE)
#define DRUMS       9               /* channel 10 */
/* Room for the voices that were cut and have a block to fade in. */
#define FADING      8

enum { ATTACK, DECAY, SUSTAIN, RELEASE, OFF };

typedef struct {
    float    att;                   /* the envelope's */
    float    level;                 /* what is constant for the note */
    float    sl;
    uint8_t  stage, ar, dr, rr;
    bool     holds;                 /* at `sl`, until the key is up */
    bool     am, vib;
    float    mult;
    uint32_t phase, inc;
    int32_t  g;                     /* where the last block left the level, Q24 */
    const int16_t *wave;
} op_t;

typedef struct {
    op_t     op[2];                 /* modulator, carrier */
    bool     used, key, pedal, fading;
    bool     fresh;                 /* `g` is not known: a note after a skip */
    bool     adds;                  /* both are heard, and neither modulates */
    bool     again;                 /* its key has been played since */
    uint8_t  ch, note, vel;
    uint8_t  up;                    /* the key went up in its first block */
    int      fb;                    /* shift; 0 none */
    int32_t  h1, h2;
    float    pitch;                 /* in semitones, before the channel's */
} voice_t;

typedef struct {
    uint8_t  program, volume, expression, pan, mod;
    uint8_t  rpn_hi, rpn_lo;
    uint8_t  range, range_cents;    /* of the bend, in semitones */
    bool     pedal, drums;
    int      bend;                  /* -8192 to 8191 */
    float    tune;                  /* semitones */
    /* From those. */
    float    att;
    float    shift;
    int32_t  l, r;                  /* Q12 */
} channel_t;

struct fmsynth {
    int       n, slots;
    uint32_t  clock;                /* blocks */
    uint32_t  stolen;
    float     master;               /* attenuation */
    float     top;                  /* the loudest voice's, lately */
    int32_t   limit;                /* Q15, where the last block left it */
    bool      xg;
    channel_t ch[16];
    float     fall[64];             /* by rate: what a block adds */
    float     rise[64];             /*          and multiplies, in an attack */
    float     loud[128];            /* attenuation of a controller's value */
    float     hit[128];             /*                and of a velocity */
    int32_t   gain[256];            /* 6 dB of levels, Q24 */
    int16_t   wave[8][1024];
    voice_t   v[];
};

/* ------------------------------------------------------------------ */
/* Tables                                                              */
/* ------------------------------------------------------------------ */

static void tables(fmsynth_t *s)
{
    for (int i = 0; i < 1024; i++) {
        const float a = (float)i * (float)M_PI / 512.0f;
        const float one = sinf(a), two = sinf(2 * a);
        const bool neg = i >= 512, q2 = (i & 256) != 0;
        /* The last is the chip's table read straight: from full, 6 dB down in
         * each 32nd of a wave, and in the second half the same backwards. */
        const int k = neg ? 1023 - i : i;
        const float w[8] = {
            one, neg ? 0 : one, fabsf(one), q2 ? 0 : fabsf(one),
            neg ? 0 : two, neg ? 0 : fabsf(two), neg ? -1.0f : 1.0f,
            (neg ? -1.0f : 1.0f) * powf(2.0f, -(float)k / 32.0f),
        };
        for (int j = 0; j < 8; j++) s->wave[j][i] = (int16_t)(w[j] * 32767.0f);
    }
    for (int i = 0; i < 256; i++) s->gain[i] = (int32_t)(powf(2.0f, -(float)i / 256.0f) * 16777215.0f);
    /*
     * The chip's rates, 4 for each step of a register. A decay adds
     * (4 + r % 4) / 8 * 2 ^ (r / 4 - 12) to the level each of its samples. An
     * attack takes that times an eighth of the level from it, rounded up,
     * which is worth 3.5 more.
     */
    for (int r = 0; r < 64; r++) {
        float step = r < 4 ? 0 : (float)(4 + (r & 3)) / 8.0f * powf(2.0f, (float)(r / 4 - 12));
        if (step > 4) step = 4;
        const float samples = CHIP_HZ * N / FMSYNTH_RATE;
        s->fall[r] = step * samples;
        s->rise[r] = powf(1.0f - (step < 1 ? step : 1) / 8.0f, samples * (step < 1 ? 1 : step));
    }
    /* General MIDI's 40 log for a controller; a key is 30 log, since FM's own
     * loudest notes are not much brighter than the rest. */
    s->loud[0] = s->hit[0] = 2 * QUIET;
    for (int i = 1; i < 128; i++) {
        const float db = -log10f((float)i / 127.0f);
        s->loud[i] = 40.0f * db / 0.1875f;
        s->hit[i] = 30.0f * db / 0.1875f;
    }
}

static inline int32_t gain_of(const fmsynth_t *s, float att)
{
    if (att <= 0) return s->gain[0];
    const int i = (int)(att * 8.0f);        /* 32 of the chip's steps to 6 dB */
    const int down = i >> 8;
    return down > 23 ? 0 : s->gain[i & 255] >> down;
}

/* ------------------------------------------------------------------ */
/* Channels                                                            */
/* ------------------------------------------------------------------ */

static void channel_set(const fmsynth_t *s, channel_t *c)
{
    c->att = s->loud[c->volume] + s->loud[c->expression];
    c->shift = c->tune + (float)c->bend / 8192.0f * ((float)c->range + (float)c->range_cents / 100.0f);
    /* As loud wherever it is. 1 and 0 are both the left. */
    const int pan = c->pan ? c->pan - 1 : 0;
    const float a = (float)pan / 126.0f * (float)M_PI / 2.0f;
    c->l = (int32_t)(cosf(a) * 1500.0f);
    c->r = (int32_t)(sinf(a) * 1500.0f);
}

static void controllers_reset(channel_t *c)
{
    c->expression = 127;
    c->mod = 0;
    c->pedal = false;
    c->bend = 0;
    c->rpn_hi = c->rpn_lo = 127;
}

static void channels_reset(fmsynth_t *s)
{
    for (int i = 0; i < 16; i++) {
        channel_t *c = &s->ch[i];
        memset(c, 0, sizeof(*c));
        controllers_reset(c);
        c->volume = 100;
        c->pan = 64;
        c->range = 2;
        c->drums = i == DRUMS;
        channel_set(s, c);
    }
    s->master = 0;
    s->xg = false;
}

/* ------------------------------------------------------------------ */
/* Envelopes                                                           */
/* ------------------------------------------------------------------ */

static void env_run(const fmsynth_t *s, op_t *o, uint32_t blocks)
{
    while (blocks) {
        switch (o->stage) {
        case ATTACK:
            if (o->ar >= 60) o->att = 0;            /* at once, and takes no time */
            else if (o->ar < 4) return;             /* never */
            else {
                o->att = (o->att + 4.5f) * s->rise[o->ar] - 4.5f;
                blocks--;
            }
            if (o->att <= 0) {
                o->att = 0;
                o->stage = DECAY;
            }
            break;
        case DECAY: {
            const float step = s->fall[o->dr];
            if (o->att < o->sl) {
                if (step <= 0) return;
                const float left = (o->sl - o->att) / step;
                if (left > (float)blocks) {
                    o->att += step * (float)blocks;
                    return;
                }
                blocks -= (uint32_t)left < blocks ? (uint32_t)left : blocks;
                o->att = o->sl;
            }
            o->stage = o->holds ? SUSTAIN : RELEASE;
            break;
        }
        case RELEASE:
            /* Through a float: the most a block falls is far under what one holds. */
            o->att += s->fall[o->rr] * (float)blocks;
            if (o->att >= QUIET) {
                o->att = QUIET;
                o->stage = OFF;
            }
            return;
        default:
            return;
        }
    }
}

static void key_up(voice_t *v)
{
    v->key = v->pedal = false;
    /* A key that is up as soon as it was down still sounds: the chip would
     * have been given longer. */
    if (v->op[1].stage == ATTACK && v->op[1].att >= QUIET && v->op[1].ar >= 4) {
        v->up = 1;
        return;
    }
    v->up = 0;
    for (int i = 0; i < 2; i++) {
        op_t *o = &v->op[i];
        if (o->stage == OFF) continue;
        o->stage = RELEASE;
        if (o->rr < 12) o->rr = 12;                 /* or it is there for a minute */
    }
}

static float played(const fmsynth_t *s, const voice_t *v)
{
    return s->hit[v->vel] + s->ch[v->ch].att + s->master;
}

/* Its level now. One that is only a modulator is not heard, whatever it does. */
static float level_of(const fmsynth_t *s, const voice_t *v)
{
    float best = 4 * QUIET;
    for (int i = v->adds ? 0 : 1; i < 2; i++) {
        const op_t *o = &v->op[i];
        if (o->stage != OFF && o->att + o->level < best) best = o->att + o->level;
    }
    return best + played(s, v);
}

/* It dies away, and is not heard, alone or under the rest. */
static bool voice_over(const fmsynth_t *s, const voice_t *v)
{
    for (int i = v->adds ? 0 : 1; i < 2; i++) if (v->op[i].stage < RELEASE) return false;
    const float at = level_of(s, v);
    return at >= UNHEARD || at >= s->top + UNDER;
}

static void top_find(fmsynth_t *s, uint32_t blocks)
{
    float top = s->top + FORGET * (float)blocks;
    for (int i = 0; i < s->slots; i++) {
        const voice_t *v = &s->v[i];
        if (!v->used || v->fading) continue;
        const float at = level_of(s, v);
        if (at < top) top = at;
    }
    s->top = top < 2 * QUIET ? top : 2 * QUIET;
}

/* ------------------------------------------------------------------ */
/* Notes                                                               */
/* ------------------------------------------------------------------ */

static float voice_hz(const fmsynth_t *s, const voice_t *v)
{
    return 440.0f * powf(2.0f, (v->pitch + s->ch[v->ch].shift - 69.0f) / 12.0f);
}

static void voice_tune(const fmsynth_t *s, voice_t *v)
{
    const float hz = voice_hz(s, v);
    for (int i = 0; i < 2; i++) {
        float x = hz * v->op[i].mult;
        /* Over the top it folds back down. Some drums are made of that; a
         * note would be out of tune, and is left out. */
        if (x > FMSYNTH_RATE / 2 && (i || v->adds) && !s->ch[v->ch].drums) x = 0;
        v->op[i].inc = (uint32_t)(int64_t)(x * (4294967296.0f / FMSYNTH_RATE));
    }
}

static void op_load(op_t *o, const uint8_t *b, float hz)
{
    static const float mult[16] = { 0.5f, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15 };
    static const uint8_t ksl[16] = { 0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64 };
    static const uint8_t ksl_shift[4] = { 8, 1, 2, 0 };
    /* The pitch as the chip has it: an octave, and ten bits in it. */
    int block = 0;
    float fnum = hz * 1048576.0f / CHIP_HZ;
    while (fnum >= 1024 && block < 7) fnum /= 2, block++;
    const int fn = fnum >= 1023 ? 1023 : (int)fnum;
    const int key = (block << 1 | fn >> 9) >> (b[0] & 0x10 ? 0 : 2);
#define RATE(x) ((x) ? ((x) * 4 + key > 63 ? 63 : (x) * 4 + key) : 0)
    o->ar = (uint8_t)RATE(b[1] >> 4);
    o->dr = (uint8_t)RATE(b[1] & 15);
    o->rr = (uint8_t)RATE(b[2] & 15);
#undef RATE
    const int sl = b[2] >> 4;
    o->sl = (float)((sl == 15 ? 31 : sl) * 16);
    int k = (ksl[fn >> 6] << 2) - ((8 - block) << 5);
    if (k < 0) k = 0;
    o->level = (float)((b[5] & 63) * 4 + (k >> ksl_shift[b[4] >> 6]));
    o->am = (b[0] & 0x80) != 0;
    o->vib = (b[0] & 0x40) != 0;
    o->holds = (b[0] & 0x20) != 0;
    o->mult = mult[b[0] & 15];
    o->att = QUIET;
    o->stage = ATTACK;
    o->phase = 0;
    o->g = 0;
}

/* How much a voice would be missed. */
static float worth(const fmsynth_t *s, const voice_t *v)
{
    /* One that has just begun has no level yet, and all of it to come. */
    float w = -(v->op[1].stage == ATTACK ? v->op[1].level + played(s, v) : level_of(s, v));
    if (!v->key && !v->pedal) w -= 20;
    if (v->again) w -= 30;              /* the new one covers it */
    return w;
}

static voice_t *voice_find(fmsynth_t *s)
{
    int used = 0;
    voice_t *free_one = NULL, *least = NULL;
    float least_w = 0;
    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (!v->used) {
            if (!free_one) free_one = v;
            continue;
        }
        if (v->fading) continue;
        used++;
        const float w = worth(s, v);
        if (!least || w < least_w) {
            least = v;
            least_w = w;
        }
    }
    if (used < s->n && free_one) return free_one;
    if (!least->again && level_of(s, least) < s->top + HEARD) s->stolen++;
    if (!free_one) return least;            /* more than FADING of them in one block */
    least->fading = true;
    return free_one;
}

static void note_off(fmsynth_t *s, int ch, int note)
{
    const channel_t *c = &s->ch[ch];
    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (!v->used || v->fading || !v->key || v->ch != ch || v->note != note) continue;
        /* A drum that dies away by itself does. Files end them at once. */
        if (c->drums && !v->op[1].holds) continue;
        if (c->pedal) {
            v->key = false;
            v->pedal = true;
        } else {
            key_up(v);
        }
    }
}

static void note_on(fmsynth_t *s, int ch, int note, int vel)
{
    const channel_t *c = &s->ch[ch];
    if (c->drums && (note < 35 || note > 81)) return;
    const uint8_t *b = k_fmbank[c->drums ? 128 + note - 35 : c->program];
    const int flags = b[0];

    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (!v->used || v->fading || v->ch != ch) continue;
        /* The same key again; and one hi-hat ends another. */
        if (v->note == note) {
            key_up(v);
            v->again = true;
        } else if (c->drums && (note == 42 || note == 44 || note == 46) &&
                 (v->note == 42 || v->note == 44 || v->note == 46)) v->fading = true;
    }

    for (int k = 0; k < (flags & 4 ? 2 : 1); k++) {
        const uint8_t *p = b + 4 + 16 * k;
        voice_t *v = voice_find(s);
        if (!v) return;
        memset(v, 0, sizeof(*v));
        v->used = v->key = true;
        v->ch = (uint8_t)ch;
        v->note = (uint8_t)note;
        v->vel = (uint8_t)vel;
        /* The bank is for Doom's player, which plays a note an octave up. */
        float n = (float)(flags & 1 || c->drums ? b[3] : note) + 12.0f + (float)(int16_t)(p[14] | p[15] << 8);
        if (n < 0) n += 12.0f;
        if (k == 1) n += ((float)b[2] / 2.0f - 64.0f) / 32.0f;
        v->pitch = n;
        v->adds = (p[6] & 1) != 0;
        const int fb = p[6] >> 1 & 7;
        v->fb = fb ? 12 - fb : 0;
        const float hz = voice_hz(s, v);
        op_load(&v->op[0], p, hz);
        op_load(&v->op[1], p + 7, hz);
        v->op[0].wave = s->wave[p[3] & 7];
        v->op[1].wave = s->wave[p[10] & 7];
        voice_tune(s, v);
    }
}

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */

static void silence(fmsynth_t *s)
{
    for (int i = 0; i < s->slots; i++) if (s->v[i].used) s->v[i].fading = true;
}

static void retune(fmsynth_t *s, int ch)
{
    channel_set(s, &s->ch[ch]);
    for (int i = 0; i < s->slots; i++) if (s->v[i].used && s->v[i].ch == ch) voice_tune(s, &s->v[i]);
}

static void pedal_up(fmsynth_t *s, int ch)
{
    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (v->used && !v->fading && v->pedal && v->ch == ch) key_up(v);
    }
}

static void keys_up(fmsynth_t *s, int ch)
{
    for (int i = 0; i < s->slots; i++) {
        const voice_t *v = &s->v[i];
        if (v->used && v->key && v->ch == ch) note_off(s, ch, v->note);
    }
}

static void controller(fmsynth_t *s, int ch, int num, int val)
{
    channel_t *c = &s->ch[ch];
    switch (num) {
    case 0:
        /* General MIDI 2's bank of drums, and XG's two. To a Sound Canvas 127
         * is its oldest instruments, so those only of a file that says XG. */
        if (val == 120 || (s->xg && val >= 126)) c->drums = true;
        else if (ch != DRUMS) c->drums = false;
        return;
    case 1:   c->mod = (uint8_t)val; return;
    case 7:   c->volume = (uint8_t)val; break;
    case 10:  c->pan = (uint8_t)val; break;
    case 11:  c->expression = (uint8_t)val; break;
    case 64:
        c->pedal = val >= 64;
        if (!c->pedal) pedal_up(s, ch);
        return;
    case 98: case 99: c->rpn_hi = c->rpn_lo = 127; return;      /* NRPN: none here */
    case 100: c->rpn_lo = (uint8_t)val; return;
    case 101: c->rpn_hi = (uint8_t)val; return;
    case 6: case 38:
        if (c->rpn_hi != 0) return;
        if (c->rpn_lo == 0) {
            if (num == 6) c->range = (uint8_t)(val > 24 ? 24 : val);
            else c->range_cents = (uint8_t)(val > 99 ? 99 : val);
        } else if (c->rpn_lo == 1 && num == 6) {
            c->tune = floorf(c->tune + 0.5f) + (float)(val - 64) / 64.0f;
        } else if (c->rpn_lo == 2 && num == 6) {
            c->tune = (float)(val - 64);
        }
        retune(s, ch);
        return;
    case 120:
        for (int i = 0; i < s->slots; i++) if (s->v[i].used && s->v[i].ch == ch) s->v[i].fading = true;
        return;
    case 121:
        controllers_reset(c);
        pedal_up(s, ch);
        retune(s, ch);
        return;
    case 123: case 124: case 125: case 126: case 127:
        keys_up(s, ch);
        return;
    default:
        return;
    }
    channel_set(s, c);
}

static void sysex(fmsynth_t *s, const uint8_t *p, uint32_t n)
{
    static const uint8_t gm[] = { 0x7E, 0x7F, 0x09 }, volume[] = { 0x7F, 0x7F, 0x04, 0x01 };
    static const uint8_t xg[] = { 0x43, 0x10, 0x4C, 0, 0, 0x7E, 0 }, gs[] = { 0x41, 0x10, 0x42, 0x12, 0x40 };
    if (n >= 4 && !memcmp(p, gm, sizeof(gm))) {
        silence(s);
        channels_reset(s);
    } else if (n >= 6 && !memcmp(p, volume, sizeof(volume))) {
        s->master = s->loud[p[5] & 127];
    } else if (n >= 7 && !memcmp(p, xg, sizeof(xg))) {
        silence(s);
        channels_reset(s);
        s->xg = true;
    } else if (n >= 8 && !memcmp(p, gs, sizeof(gs))) {
        if (p[5] == 0 && p[6] == 0x7F) {
            silence(s);
            channels_reset(s);
        } else if ((p[5] & 0xF0) == 0x10 && p[6] == 0x15) {
            /* A part's drums. Part 0 is channel 10, and then the others. */
            const int part = p[5] & 15;
            s->ch[part == 0 ? 9 : part <= 9 ? part - 1 : part].drums = p[7] != 0;
        }
    }
}

void fmsynth_event(fmsynth_t *s, const midi_event_t *ev)
{
    const int ch = ev->status & 15;
    channel_t *c = &s->ch[ch];
    const int a = ev->a & 127, b = ev->b & 127;
    switch (ev->status & 0xF0) {
    case 0x80: note_off(s, ch, a); break;
    case 0x90:
        if (b) note_on(s, ch, a, b);
        else note_off(s, ch, a);
        break;
    case 0xB0: controller(s, ch, a, b); break;
    case 0xC0: c->program = (uint8_t)a; break;
    case 0xE0:
        c->bend = (b << 7 | a) - 8192;
        retune(s, ch);
        break;
    case 0xF0: if (ev->sysex) sysex(s, ev->sysex, ev->sysex_len); break;
    default: break;
    }
}

void fmsynth_release(fmsynth_t *s)
{
    for (int i = 0; i < 16; i++) s->ch[i].pedal = false;
    for (int i = 0; i < s->slots; i++) if (s->v[i].used && !s->v[i].fading) key_up(&s->v[i]);
}

/* ------------------------------------------------------------------ */
/* Sound                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int32_t g0, d0, g1, d1;         /* levels, and what a frame adds */
    uint32_t i0, i1;
    int32_t l, r;
} run_t;

/* A block of a voice, added to `mix`. A modulator at its loudest moves the
 * carrier four waves, as the chip's does. */
static void voice_run(voice_t *v, const run_t *k, int32_t *mix)
{
    uint32_t p0 = v->op[0].phase, p1 = v->op[1].phase;
    int32_t g0 = k->g0, g1 = k->g1, h1 = v->h1, h2 = v->h2;
    const int32_t d0 = k->d0, d1 = k->d1, l = k->l, r = k->r;
    const uint32_t i0 = k->i0, i1 = k->i1;
    const int16_t *const w0 = v->op[0].wave, *const w1 = v->op[1].wave;
    const int fb = v->fb;
    const int32_t any = fb ? -1 : 0;
    if (v->adds) {
        for (int i = 0; i < N; i++) {
            const int32_t m = w0[((p0 >> 22) + (uint32_t)(((h1 + h2) & any) >> fb)) & 1023] * (g0 >> 9) >> 15;
            const int32_t c = (w1[p1 >> 22] * (g1 >> 9) >> 15) + m;
            h2 = h1;
            h1 = m;
            p0 += i0; p1 += i1; g0 += d0; g1 += d1;
            mix[2 * i] += c * l >> 12;
            mix[2 * i + 1] += c * r >> 12;
        }
    } else {
        for (int i = 0; i < N; i++) {
            const int32_t m = w0[((p0 >> 22) + (uint32_t)(((h1 + h2) & any) >> fb)) & 1023] * (g0 >> 9) >> 15;
            const int32_t c = w1[((p1 >> 22) + (uint32_t)(m >> 3)) & 1023] * (g1 >> 9) >> 15;
            h2 = h1;
            h1 = m;
            p0 += i0; p1 += i1; g0 += d0; g1 += d1;
            mix[2 * i] += c * l >> 12;
            mix[2 * i + 1] += c * r >> 12;
        }
    }
    v->op[0].phase = p0;
    v->op[1].phase = p1;
    v->h1 = h1;
    v->h2 = h2;
}

/* 0 to 1 and back, `hz` times a second. */
static float triangle(uint32_t clock, float hz)
{
    const uint32_t step = (uint32_t)(hz * N / FMSYNTH_RATE * 4294967296.0f);
    const float x = (float)(clock * step >> 8) / 16777216.0f;
    return x < 0.5f ? 2 * x : 2 - 2 * x;
}

static void block(fmsynth_t *s, int16_t *out)
{
    int32_t mix[2 * N] = { 0 };
    const float am = triangle(s->clock, 3.7f) * 5.3f;               /* 1 dB */
    const float vib = triangle(s->clock, 6.1f) * 2 - 1;
    s->clock++;
    top_find(s, 1);

    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (!v->used) continue;
        const channel_t *c = &s->ch[v->ch];
        const float with = played(s, v);
        run_t k;
        int32_t *const g[2] = { &k.g0, &k.g1 }, *const d[2] = { &k.d0, &k.d1 };
        uint32_t *const inc[2] = { &k.i0, &k.i1 };
        for (int j = 0; j < 2; j++) {
            op_t *o = &v->op[j];
            const float level = o->level + (o->am ? am : 0) + (j || v->adds ? with : 0);
            if (v->fresh) o->g = gain_of(s, o->att + level);
            int32_t to = 0;
            if (!v->fading) {
                env_run(s, o, 1);
                to = o->stage == OFF ? 0 : gain_of(s, o->att + level);
            }
            *g[j] = o->g;
            *d[j] = (to - o->g) / N;
            o->g = to;
            *inc[j] = o->inc;
            if ((o->vib || c->mod) && !c->drums) {
                /* 7 cents of the instrument's, 50 of the wheel's. */
                const float cents = vib * ((o->vib ? 7.0f : 0) + (float)c->mod * (50.0f / 127.0f));
                *inc[j] = (uint32_t)((float)o->inc * (1.0f + cents * 0.00057762f));
            }
        }
        v->fresh = false;
        if (v->up) key_up(v);
        k.l = c->l;
        k.r = c->r;
        voice_run(v, &k, mix);
        if (v->fading || voice_over(s, v)) v->used = false;
    }

    /* Many loud notes at once are more than 16 bits. The level comes down in
     * the block that needs it, all of which is here, and goes back slowly. */
    int32_t peak = 0;
    for (int i = 0; i < 2 * N; i++) {
        const int32_t a = mix[i] < 0 ? -mix[i] : mix[i];
        if (a > peak) peak = a;
    }
    int32_t from = s->limit, to = from + 24 < 32768 ? from + 24 : 32768;
    if (peak > 32000) {
        const int32_t most = (int32_t)(((int64_t)32000 << 15) / peak);
        if (most < to) to = most;
        if (most < from) from = most;
    }
    s->limit = to;
    for (int i = 0; i < N; i++) {
        const int32_t q = from + (to - from) * i / N;
        out[2 * i] = (int16_t)((int64_t)mix[2 * i] * q >> 15);
        out[2 * i + 1] = (int16_t)((int64_t)mix[2 * i + 1] * q >> 15);
    }
}

void fmsynth_render(fmsynth_t *s, int16_t *out, int blocks)
{
    for (int i = 0; i < blocks; i++) block(s, out + 2 * N * i);
}

void fmsynth_skip(fmsynth_t *s, uint32_t blocks)
{
    if (!blocks) return;
    s->clock += blocks;
    top_find(s, blocks);
    for (int i = 0; i < s->slots; i++) {
        voice_t *v = &s->v[i];
        if (!v->used) continue;
        for (int j = 0; j < 2; j++) {
            op_t *o = &v->op[j];
            if (v->up) env_run(s, o, 1);
            o->phase += o->inc * (blocks * N);
        }
        if (v->up) key_up(v);
        for (int j = 0; j < 2; j++) env_run(s, &v->op[j], blocks);
        v->fresh = true;
        if (v->fading || voice_over(s, v)) v->used = false;
    }
}

/* ------------------------------------------------------------------ */

int fmsynth_active(const fmsynth_t *s)
{
    int n = 0;
    for (int i = 0; i < s->slots; i++) n += s->v[i].used;
    return n;
}

uint32_t fmsynth_stolen(const fmsynth_t *s) { return s->stolen; }

void fmsynth_reset(fmsynth_t *s)
{
    memset(s->v, 0, (size_t)s->slots * sizeof(s->v[0]));
    s->clock = s->stolen = 0;
    s->limit = 32768;
    s->top = 2 * QUIET;
    channels_reset(s);
}

fmsynth_t *fmsynth_open(int voices)
{
    const int slots = voices + FADING;
    fmsynth_t *s = heap_caps_calloc(1, sizeof(*s) + (size_t)slots * sizeof(s->v[0]), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return NULL;
    s->n = voices;
    s->slots = slots;
    tables(s);
    fmsynth_reset(s);
    return s;
}

void fmsynth_close(fmsynth_t *s) { heap_caps_free(s); }
