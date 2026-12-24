/*
 * chapters.h -- the chapters of one file, an audiobook's: when each starts
 * and what it is called. mp4seek.c reads them; the players step by them.
 *
 * A seek here is to a whole second, so it lands up to a second before the
 * chapter it was for. chapters_at() allows for that: without it the screen
 * would name the chapter before, and next would go to the same place again.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 17 KB when full. A book with more has the first 256. */
#define CHAPTERS_MAX        (256)
#define CHAPTER_TITLE_MAX   (64)
/* A second, and the frame a landing is rounded down to (ALAC's 93 ms). */
#define CHAPTER_EARLY_MS    (1100)
/* Previous goes to the start of this one if it is further in than this. */
#define CHAPTER_AGAIN_MS    (3000)

typedef struct {
    uint32_t ms;
    char     title[CHAPTER_TITLE_MAX];      /* UTF-8; "" where there is none */
} chapter_t;

typedef struct {
    int       n;            /* two or more; in order, no two at one time */
    chapter_t c[CHAPTERS_MAX];
} chapters_t;

/* Which one `ms` is in, or -1 before the first. */
static inline int chapters_at(const chapters_t *t, uint32_t ms)
{
    int lo = -1, hi = t ? t->n : 0;
    while (hi - lo > 1) {
        const int mid = lo + (hi - lo) / 2;
        if (t->c[mid].ms <= ms + CHAPTER_EARLY_MS) lo = mid;
        else hi = mid;
    }
    return lo;
}

/* The second to seek to for the next chapter (dir > 0) or the one before
 * (dir < 0); -1 if that is not in this file. */
static inline int32_t chapters_step(const chapters_t *t, uint32_t ms, int dir)
{
    if (!t || t->n < 2) return -1;
    int at = chapters_at(t, ms);
    if (dir > 0) at++;
    else if (at < 0 || ms <= t->c[at].ms + CHAPTER_AGAIN_MS) at--;
    return at >= 0 && at < t->n ? (int32_t)(t->c[at].ms / 1000) : -1;
}

#ifdef __cplusplus
}
#endif
