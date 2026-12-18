/*
 * stationform.h -- a station typed on the Tab5's own screen: its stream
 * address and a name, with feckless_keyboard, into stations.m3u.
 *
 * The radio menu's "Add a station by phone..." row is the portal's form
 * (PORTAL_MODE_STATION), from before the player had a keyboard on its
 * screen. That row stays -- a long address is easier pasted on a phone --
 * and this is the one that needs nothing but the player.
 *
 * Drawn and tapped by the chooser on ui_task, as netform is by the panel.
 * It writes nothing: SAVE hands the pair to the chooser, which hands it
 * to the player task, because stations_append() opens the card and
 * stations.h keeps ui_task off it.
 *
 * The rules for what may go in the file are stationlist.h's, the same
 * ones the portal, the web page and MPD use. This only adds https:// to
 * an address typed without a scheme, as the podcast feed's field does.
 *
 *   Add a station
 *   Address  [stream.example.org/jazz.mp3_    ]
 *   Name     [Night Jazz                      ]
 *   the note, two lines
 *   [ Cancel ]                    [  Save  ]
 *   the keyboard, four rows
 *              [   space   ]
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "feckless_keyboard.h"
#include "stationlist.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a tap did. */
typedef enum {
    STATIONFORM_NONE = 0,   /* nothing: no need to redraw */
    STATIONFORM_REDRAW,
    STATIONFORM_CLOSE,      /* Cancel */
    STATIONFORM_SAVE,       /* Save, and the pair passed stationlist.h:
                             * f->url (with its scheme) and f->name (may
                             * be empty: the list shows the host) */
} stationform_result_t;

/* Why Save was refused, for the note. */
typedef enum {
    STATIONFORM_NOTE_NONE = 0,
    STATIONFORM_NOTE_BAD_URL,   /* not http(s), a space, or too long */
    STATIONFORM_NOTE_BAD_NAME,  /* starts with '#' */
} stationform_note_t;

typedef struct {
    /* where: stationform_fit() */
    int x, y, w, h;
    int row_h;
    int scale;
    /* colours, the app's */
    uint16_t bg, row, field, key, text, dim, edge, go, bad, on;

    char url[STATION_URL_MAX];
    char name[STATION_NAME_MAX];
    int focus;                  /* 0 the address, 1 the name */
    stationform_note_t note;
    kbd_t kb;
} stationform_t;

/* The rectangle it fills; then the colours, then stationform_begin(). */
void stationform_fit(stationform_t *f, int x, int y, int w, int h);

/* Empty fields, the address focused, the keyboard placed and unshifted. */
void stationform_begin(stationform_t *f);

/* The whole rectangle, into the framebuffer. The caller blits. */
void stationform_draw(const stationform_t *f);

/* A press at (tx, ty), its first frame only. */
stationform_result_t stationform_tap(stationform_t *f, int tx, int ty);

#ifdef __cplusplus
}
#endif
