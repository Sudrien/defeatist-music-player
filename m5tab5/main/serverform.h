/*
 * serverform.h -- the login of the listener's music server, typed on the
 * Tab5's own screen with feckless_keyboard: address, user, password.
 *
 * 10033. stationform.h's shape, with a row more. It tries nothing: LOGIN
 * hands the three to musicpage.c, which hands them to musicsrv.c and tells
 * this what came of it.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "feckless_keyboard.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SERVERFORM_NONE = 0,    /* nothing: no need to redraw */
    SERVERFORM_REDRAW,
    SERVERFORM_CLOSE,       /* Cancel */
    SERVERFORM_LOGIN,       /* Save, with nothing empty */
} serverform_result_t;

enum { SERVERFORM_ADDRESS, SERVERFORM_USER, SERVERFORM_PASSWORD, SERVERFORM_FIELDS };

#define SERVERFORM_TEXT_MAX 128

typedef struct {
    int x, y, w, h;         /* where: serverform_fit() */
    int row_h;
    int scale;
    uint16_t bg, field, key, text, dim, edge, go, bad, on;      /* the app's */
    char f[SERVERFORM_FIELDS][SERVERFORM_TEXT_MAX];
    int focus;
    const char *said;       /* in place of the field's note; NULL: that */
    bool said_bad;          /* and in which colour */
    kbd_t kb;
} serverform_t;

/* The rectangle it fills; then the colours and the fields, then
 * serverform_begin(), which places the keyboard and goes to the first
 * field that is empty. */
void serverform_fit(serverform_t *f, int x, int y, int w, int h);
void serverform_begin(serverform_t *f);
void serverform_draw(const serverform_t *f);
serverform_result_t serverform_tap(serverform_t *f, int tx, int ty);

#ifdef __cplusplus
}
#endif
