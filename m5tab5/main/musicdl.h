/*
 * musicdl.h -- a music server's songs, fetched to a volume one after
 * another.
 *
 * 10032. feckless_fetch does the fetching, one file at a time for the whole
 * player, so a podcast's episode and these wait for each other. What is
 * here is the queue, and no task: musicdl_poll() on ui_task begins the
 * next when nothing runs. The queue is not kept over a restart; a part
 * file is, and is gone on from when its song is asked for again.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSICDL_MAX 256

typedef enum {
    MUSICDL_NONE,           /* not asked for, or done with */
    MUSICDL_WAITING,
    MUSICDL_RUNNING,
    MUSICDL_FAILED,         /* until it is asked for again */
} musicdl_state_t;

/* `id` is the server's, `path` where it is to go (songpath_full()). False
 * if the queue is full. One that is there already is not added again. */
bool musicdl_add(const char *id, const char *path);

/* No longer. */
void musicdl_cancel(const char *path);

/* And its percentage, or -1. */
musicdl_state_t musicdl_state(const char *path, int *percent);

/* How many have come or been given up, ever: moves when a volume has
 * something new on it. And whether any waits or runs. */
uint32_t musicdl_ended(void);
bool     musicdl_busy(void);

/* From ui_task, every pass, whatever is on the screen. Everything here is
 * ui_task's but this file's callback. */
void musicdl_poll(void);

#ifdef __cplusplus
}
#endif
