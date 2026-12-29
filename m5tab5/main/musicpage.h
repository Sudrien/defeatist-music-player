/*
 * musicpage.h -- the listener's music server on the screen: its artists,
 * their albums, the newest, a search, and an album's songs, which are
 * fetched to a volume and played from there.
 *
 * 10033. A page over the chooser, as stationform is, opened from a volume's
 * first row and filling that volume. The chooser draws nothing and reads no
 * tap while it is open. All on ui_task; the lists come from musicsrv.c's
 * task and the songs from musicdl.c's queue, so nothing here waits, and the
 * card is only asked which files are there.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MUSICPAGE_NONE = 0,
    MUSICPAGE_CLOSE,        /* back to the chooser */
    MUSICPAGE_QUIT,         /* and out of that: its X */
    MUSICPAGE_PLAY,         /* musicpage_path() is a file: play it, and its folder */
} musicpage_result_t;

/* `mount`: where a volume is, whose Music folder songs go to; `label`, its
 * name. Both are copied. */
void musicpage_open(const char *mount, const char *label);

/* Every pass while it is open. True if it drew, and blitted. */
bool musicpage_draw(void);

/* A press at (x, y), its first frame only. */
musicpage_result_t musicpage_tap(int x, int y);
const char *musicpage_path(void);

/* What is heard, so that its row is marked; browser_set_playing()'s. */
void musicpage_playing(const char *path);

#ifdef __cplusplus
}
#endif
