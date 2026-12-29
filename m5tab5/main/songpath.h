/*
 * songpath.h -- where a music server's song goes on a volume.
 *
 * 10031. <mount>/Music/<album's artist>/<album>/01 <song>.flac, or
 * 2-01 <song>.flac where the album has several discs: the CardputerZero's
 * layout (its app/music_server.h, 10029), so that a card goes between the
 * two. The names are podpath.h's, but none begins with a dot: "...And
 * Justice" would be a folder storage_is_hidden() leaves out.
 *
 * NO FREERTOS AND NO ALLOCATION, so songpathtest covers all of it.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "podpath.h"

/* A folder "<artist>/<album>", and a song's name with no extension, with
 * room for the " (2)" of a second one of the same name. */
#define SONGPATH_ALBUM_MAX  (2 * PODPATH_NAME_MAX + 2)
#define SONGPATH_FILE_MAX   (PODPATH_NAME_MAX + 8)
#define SONGPATH_EXT_MAX    6
#define SONGPATH_MOUNT_MAX  32
#define SONGPATH_MAX        (SONGPATH_MOUNT_MAX + 8 + SONGPATH_ALBUM_MAX + SONGPATH_FILE_MAX + 1 + SONGPATH_EXT_MAX)

static inline void songpath_name(const char *in, char out[PODPATH_NAME_MAX + 1])
{
    podpath_name(in, out, PODPATH_NAME_MAX + 1);
    if (out[0] == '.') out[0] = '_';
}

static inline void songpath_album(const char *artist, const char *album, char out[SONGPATH_ALBUM_MAX])
{
    char a[PODPATH_NAME_MAX + 1], b[PODPATH_NAME_MAX + 1];
    songpath_name(artist, a);
    songpath_name(album, b);
    snprintf(out, SONGPATH_ALBUM_MAX, "%s/%s", a, b);
}

/* `discs`: whether its album has several. */
static inline void songpath_file(int disc, int track, const char *title, bool discs, char out[SONGPATH_FILE_MAX])
{
    char t[256 + 32], n[PODPATH_NAME_MAX + 1];
    if (track > 0 && discs) snprintf(t, sizeof(t), "%d-%02d %.255s", disc > 0 ? disc : 1, track, title);
    else if (track > 0)     snprintf(t, sizeof(t), "%02d %.255s", track, title);
    else                    snprintf(t, sizeof(t), "%.255s", title);
    songpath_name(t, n);
    snprintf(out, SONGPATH_FILE_MAX, "%s", n);
}

/* " (2)" after a name that was there already. */
static inline void songpath_again(char file[SONGPATH_FILE_MAX], int nth)
{
    const size_t n = strlen(file);
    if (nth > 1 && nth < 1000) snprintf(file + n, SONGPATH_FILE_MAX - n, " (%d)", nth);
}

/* A server's word for a file's kind, made an extension: "FLAC" is "flac".
 * "" for one that is no extension, which "../sh" is not. */
static inline void songpath_ext(const char *suffix, char out[SONGPATH_EXT_MAX])
{
    size_t n = 0;
    for (; suffix[n]; n++) {
        char c = suffix[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (n + 1 >= SONGPATH_EXT_MAX || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            out[0] = '\0';
            return;
        }
        out[n] = c;
    }
    out[n] = '\0';
}

static inline bool songpath_full(const char *mount, const char *album, const char *file, const char *ext,
                                 char out[SONGPATH_MAX])
{
    const int n = snprintf(out, SONGPATH_MAX, "%s/Music/%s/%s.%s", mount, album, file, ext);
    return n > 0 && n < SONGPATH_MAX;
}
