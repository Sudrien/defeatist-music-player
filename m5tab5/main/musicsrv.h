/*
 * musicsrv.h -- the listener's own music server (subsonic.h): the login,
 * tried and then kept, and its lists.
 *
 * 10031. One list at a time, the last one asked for: artists, an artist's
 * albums, the newest, a search, or an album's songs. Asking again while
 * one is fetched drops that one's answer. All of it is on a task of its
 * own that is there while something is asked; nothing here blocks.
 *
 * The password is not kept, only the token made from it and its salt.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "songpath.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSICSRV_ID_MAX    128
#define MUSICSRV_NAME_MAX  160
#define MUSICSRV_ROWS_MAX  2000        /* artists; more are found by a search */

typedef enum {
    MUSICSRV_NOTHING,       /* nothing asked */
    MUSICSRV_ASKING,
    MUSICSRV_HERE,
    MUSICSRV_NO_ANSWER,
    MUSICSRV_NOT_ONE,       /* something answered that is no music server */
    MUSICSRV_REFUSED,       /* the user or the password */
    MUSICSRV_GONE,          /* it no longer has that */
    MUSICSRV_FAILED,        /* no memory, no task, or NVS would not take it */
} musicsrv_state_t;

typedef enum {
    MUSICSRV_HELLO,         /* musicsrv_login()'s */
    MUSICSRV_ARTISTS,
    MUSICSRV_ALBUMS_OF,     /* an artist's id */
    MUSICSRV_NEWEST,
    MUSICSRV_SEARCH,        /* a term */
    MUSICSRV_SONGS_OF,      /* an album's id */
} musicsrv_what_t;

typedef struct {
    enum { MUSICSRV_ARTIST, MUSICSRV_ALBUM, MUSICSRV_SONG } kind;
    char id[MUSICSRV_ID_MAX];
    char name[MUSICSRV_NAME_MAX];
    int  number;                        /* an album's year, a song's seconds; 0: not said */
    char file[SONGPATH_FILE_MAX];       /* a song's: where it goes */
    char ext[SONGPATH_EXT_MAX];         /* "": of a kind not played */
} musicsrv_row_t;

/* Once, on an internal-RAM stack, after nvsns_migrate(): reads NVS. */
void musicsrv_init(void);

/* Whether a login is kept; its address and user, for a form ("" if none).
 * Either may be NULL. Any task. */
bool musicsrv_kept(char *base, size_t base_size, char *user, size_t user_size);

/* Tries it, and keeps it if the server takes it: musicsrv_state() of
 * MUSICSRV_HELLO. False if the address is none or something is missing. */
bool musicsrv_login(const char *address, const char *user, const char *password);

/* Asks for a list. `about` may be NULL where there is nothing to say. */
void musicsrv_ask(musicsrv_what_t what, const char *about);

/* What became of the last thing asked; how many rows, the folder an
 * album's songs go in (songpath_album()), and a generation that moves
 * with every change. Any pointer may be NULL. Any task. */
musicsrv_state_t musicsrv_state(int *n, char album[SONGPATH_ALBUM_MAX], uint32_t *gen);
bool musicsrv_row(int i, musicsrv_row_t *out);

/* The address a song is fetched from. It has the token in it: never to be
 * logged or shown. False with no login, or if it does not fit. */
bool musicsrv_song_url(const char *id, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
