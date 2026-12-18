/*
 * mpd_side.h -- the Tab5's MPD server (mpd.c) and its library (medialib.c),
 * built as they are, and the side of them that is this player's: what its
 * ui_task does there, its settings, its stations, and which addresses may.
 *
 * All of it is for the screen's thread. Paths are real ones.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* `addresses` is the file of those that may. */
void mpdside_init(const char *addresses);
/* Four times a second: the server up or down, at `port`; the folders
 * indexed when they come, while it is wanted. True if it is up. */
bool mpdside_poll(bool on, int port, const char *ip);
/* Until its thread has gone. */
void mpdside_end(void);
bool mpdside_running(void);
int mpdside_clients(void);

/* --- what the clients ask for, in order ---------------------------------- */

typedef enum {
    MPDSIDE_NONE, MPDSIDE_TOGGLE, MPDSIDE_PLAY, MPDSIDE_PAUSE, MPDSIDE_NEXT, MPDSIDE_PREV,
    MPDSIDE_SEEK,           /* value: seconds */
    MPDSIDE_VOLUME, MPDSIDE_REPLAYGAIN, MPDSIDE_ORDER,
    MPDSIDE_CROSSFADE,      /* value: seconds */
    MPDSIDE_PLAY_ID,        /* id, from `value` seconds */
    MPDSIDE_OPEN,           /* path: a station's URL, and its name in `name` */
    MPDSIDE_ADD,            /* path, at value, or at the end: -1 */
    MPDSIDE_DELETE, MPDSIDE_MOVE,       /* id; to value */
    MPDSIDE_CLEAR, MPDSIDE_SHUFFLE,
    MPDSIDE_LOAD,           /* path: a playlist's */
} mpdside_kind_t;

typedef struct {
    mpdside_kind_t kind;
    int value;
    uint32_t id, seq;
    char path[4096], name[128];
} mpdside_ask_t;

/* False: nothing waits. Those from ADD on are to be answered by seq. */
bool mpdside_take(mpdside_ask_t *a);
typedef enum { MPDSIDE_OK, MPDSIDE_NO_FILE, MPDSIDE_NOT_TRACK, MPDSIDE_FULL, MPDSIDE_BAD_POS, MPDSIDE_GONE } mpdside_how_t;
void mpdside_done(uint32_t seq, mpdside_how_t how, uint32_t id);
/* Each track of a playlist that is there, to `add`, until it says no. False
 * if there is no such playlist. */
bool mpdside_playlist(const char *path, bool (*add)(void *ctx, const char *track), void *ctx);

/* --- what there is, for them ---------------------------------------------- */

typedef struct {
    char title[128], artist[96], album[96];
    char path[4096];        /* a file's, or a station's URL */
    bool station, playing, can_seek, known;     /* known: pos and len */
    uint32_t pos_sec, len_sec;
    int volume, order;
    bool replaygain;
    int crossfade;          /* seconds, 0 off */
    int queue_at;           /* what is heard, in the list; -1 */
} mpdside_state_t;
/* Says too that what has been taken is done. */
void mpdside_publish(const mpdside_state_t *s);
/* A drive has come or gone. */
void mpdside_media_changed(void);

/* --- who may (approvelist.h) ----------------------------------------------- */

bool mpdside_asking(char *who, size_t size);
void mpdside_answer(bool yes);
int mpdside_allowed(void);
void mpdside_forget(void);

/* --- the library ------------------------------------------------------------ */

/* Tracks seen so far, or in all; whether it is being gone through now; and
 * whether a folder could not be. */
typedef struct { int tracks; bool busy, failed; } mpdside_library_t;
mpdside_library_t mpdside_library(void);
void mpdside_reindex(void);

#ifdef __cplusplus
}
#endif
