/*
 * audiopick.h -- 10007: the audio track of the file being heard, where it
 * has several, for the panel to show and change. In player.c, which has the
 * file open; both calls are ui_task's.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>

#include "audiotrack.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool chosen;                /* by the listener; else the file's own */
    char label[AUDIOTRACK_LABEL_MAX];   /* the one that plays */
} audiopick_t;

/* False if there is nothing to choose: one track, a station, nothing on. */
bool audiopick_get(audiopick_t *out);

/* The next one, round: the file's own choice, then each track. The file is
 * started again in it where it is, and the choice goes in its .rgcache. */
void audiopick_next(void);

#ifdef __cplusplus
}
#endif
