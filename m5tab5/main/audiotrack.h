/*
 * audiotrack.h -- one of the audio tracks of a file that has several: a
 * film's languages, a concert's commentary. mp4seek.c fills these in, and
 * what lets a listener choose shows them.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#ifdef __cplusplus
extern "C" {
#endif

/* More than any film has; past it, the rest are not offered. */
#define AUDIOTRACK_MAX      (8)
#define AUDIOTRACK_NAME_MAX (32)
#define AUDIOTRACK_LABEL_MAX (64)

typedef struct {
    uint32_t id;            /* the file's own number for it, never 0 */
    char     lang[4];       /* ISO 639-2, "jpn"; "" where the file does not say */
    char     name[AUDIOTRACK_NAME_MAX];     /* its title, UTF-8; often "" */
    uint8_t  channels;
    bool     enabled;       /* the file's own default has this set */
    bool     aside;         /* a commentary, or a description for the blind */
} audiotrack_t;

/*
 * Languages by their own names, for the ones whose letters both players
 * have; any other is shown as the file's three letters. Both of a
 * language's codes, where ISO 639-2 has two, and the two-letter one,
 * which is what an 'elng' box starts with.
 */
typedef struct { char two[3], code[4], other[4]; const char *name; } audiotrack_lang_t;

static inline const audiotrack_lang_t *audiotrack_lang(const char *code)
{
    static const audiotrack_lang_t k[] = {
        { "en", "eng", "",    "English" },
        { "ja", "jpn", "",    "日本語" },
        { "zh", "zho", "chi", "中文" },
        { "es", "spa", "",    "Español" },
        { "pt", "por", "",    "Português" },
        { "fr", "fra", "fre", "Français" },
        { "it", "ita", "",    "Italiano" },
        { "de", "deu", "ger", "Deutsch" },
        { "nl", "nld", "dut", "Nederlands" },
        { "sv", "swe", "",    "Svenska" },
        { "no", "nor", "nob", "Norsk" },
        { "da", "dan", "",    "Dansk" },
        { "fi", "fin", "",    "Suomi" },
        { "pl", "pol", "",    "Polski" },
        { "cs", "ces", "cze", "Čeština" },
        { "hu", "hun", "",    "Magyar" },
        { "tr", "tur", "",    "Türkçe" },
        { "ko", "kor", "",    "한국어" },
        { "ru", "rus", "",    "Русский" },
        { "uk", "ukr", "",    "Українська" },
    };
    if (!code || !code[0]) return NULL;
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        if (!strcasecmp(code, k[i].two) || !strcasecmp(code, k[i].code) ||
            (k[i].other[0] && !strcasecmp(code, k[i].other))) return &k[i];
    }
    return NULL;
}

/*
 * What to call it: "日本語", with its title after it if it has one. The
 * number in the file goes first when it says no language, or when another
 * has the same words. Never cut inside a letter.
 */
static inline void audiotrack_words(const audiotrack_t *t, int nth, bool number,
                                    char *out, size_t cap)
{
    const audiotrack_lang_t *l = audiotrack_lang(t->lang);
    const char *lang = l ? l->name : t->lang;
    char num[16] = "";
    if (number || (!lang[0] && !t->name[0])) snprintf(num, sizeof(num), "%d", nth + 1);
    const int n = snprintf(out, cap, "%s%s%s%s%s", num,
                           num[0] && (lang[0] || t->name[0]) ? " " : "", lang,
                           lang[0] && t->name[0] ? ", " : "", t->name);
    if (n < 0 || (size_t)n < cap) return;
    size_t e = cap - 1;             /* back over the letter that was cut */
    while (e > 0 && ((unsigned char)out[e - 1] & 0xC0) == 0x80) e--;
    if (e > 0 && ((unsigned char)out[e - 1] & 0x80)) e--;
    out[e] = '\0';
}

static inline void audiotrack_label(const audiotrack_t *t, int n, int i,
                                    char *out, size_t cap)
{
    bool same = false;
    audiotrack_words(&t[i], i, false, out, cap);
    for (int k = 0; k < n && !same; k++) {
        char o[AUDIOTRACK_LABEL_MAX];
        if (k == i) continue;
        audiotrack_words(&t[k], k, false, o, sizeof(o));
        same = strcmp(o, out) == 0;
    }
    if (same) audiotrack_words(&t[i], i, true, out, cap);
}

/* The one to play when nobody has chosen: not an aside if there is
 * anything else, then one the file enables, then the first. -1 of none. */
static inline int audiotrack_auto(const audiotrack_t *t, int n)
{
    int best = -1, score = -1;
    for (int i = 0; i < n; i++) {
        const int s = (t[i].aside ? 0 : 2) + (t[i].enabled ? 1 : 0);
        if (s > score) { best = i; score = s; }
    }
    return best;
}

#ifdef __cplusplus
}
#endif
