/*
 * stationformtest.c -- stationform.c (9058) on a host, under ASan, with
 * gfx.c and feckless_keyboard.c themselves: the form fits portrait and
 * landscape, typing goes where the focus is, an address gets https://
 * when it has no scheme, Save refuses what stationlist.h refuses, and
 * what Save hands on is what stations_append() would write.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "stationform.h"

static int fails, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) { fails++; fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static void fit(stationform_t *f)
{
    memset(f, 0, sizeof *f);
    stationform_fit(f, 0, 0, gfx_w(), gfx_h());
    f->bg = 0x0000; f->row = 0x1111; f->field = 0x2222; f->key = 0x3333; f->text = 0xffff;
    f->dim = 0x7777; f->edge = 0x4444; f->go = 0x07e0; f->bad = 0xf800; f->on = 0x0410;
    stationform_begin(f);
}

/* A point on the keyboard that types ch with the state as it is. */
static bool key_at(const stationform_t *f, int ch, int *x, int *y)
{
    for (int ty = f->kb.y + 2; ty < f->kb.y + KBD_ROWS * f->kb.key_h; ty += f->kb.key_h / 2) {
        for (int tx = f->kb.x + 2; tx < f->kb.x + f->kb.w; tx += 4) {
            kbd_t k = f->kb;
            if (kbd_hit(&k, tx, ty) == ch) { *x = tx; *y = ty; return true; }
        }
    }
    return false;
}

/* The state keys, shift and #+, in the order the scan meets them. */
static int state_keys(const stationform_t *f, int xs[2], int ys[2])
{
    int n = 0, last_x = -100, last_y = -100;
    for (int ty = f->kb.y + 2; ty < f->kb.y + KBD_ROWS * f->kb.key_h && n < 2; ty += f->kb.key_h) {
        for (int tx = f->kb.x + 2; tx < f->kb.x + f->kb.w && n < 2; tx += 4) {
            kbd_t k = f->kb;
            if (kbd_hit(&k, tx, ty) != KBD_STATE) continue;
            if (ty == last_y && tx - last_x < f->kb.w / KBD_UNITS) continue;   /* the same key */
            xs[n] = tx; ys[n] = ty; n++;
            last_x = tx; last_y = ty;
        }
    }
    return n;
}

/* Types s through the keys, trying the shift and symbol states until a
 * character has a key: a person's way, not the field's back door. */
static bool type_str(stationform_t *f, const char *s)
{
    for (; *s; s++) {
        int x, y;
        if (*s == ' ') {
            stationform_tap(f, f->x + f->w / 2, f->kb.y + KBD_ROWS * f->kb.key_h + f->row_h / 8 + 2);
            continue;
        }
        bool found = key_at(f, (unsigned char)*s, &x, &y);
        for (int tries = 0; !found && tries < 8; tries++) {
            int sx[2], sy[2];
            if (state_keys(f, sx, sy) < 2) return false;
            const int which = tries & 1;       /* #+, shift, #+, shift ... */
            stationform_tap(f, sx[which], sy[which]);
            found = key_at(f, (unsigned char)*s, &x, &y);
        }
        if (!found) return false;
        if (stationform_tap(f, x, y) == STATIONFORM_NONE) return false;
        f->kb.shift = KBD_SHIFT_OFF;
        f->kb.symbols = false;
    }
    return true;
}

/* Where the fields and buttons are: found by drawing nothing, from the
 * same rectangle the form uses -- netform's ENTER rows. */
static int row_y(const stationform_t *f, int n) { return f->y + n * (f->row_h + f->row_h / 8) + 2; }
static void tap_url(stationform_t *f)  { stationform_tap(f, f->x + f->w - 10, row_y(f, 1)); }
static void tap_name(stationform_t *f) { stationform_tap(f, f->x + f->w - 10, row_y(f, 2)); }
static int buttons_y(const stationform_t *f)
{
    const int g = f->row_h / 8, small = f->scale > 1 ? f->scale - 1 : 1;
    const int note_h = 2 * (GFX_GLYPH_H(small) + 4) + g;
    return f->y + 3 * (f->row_h + g) + note_h + 2;
}
static stationform_result_t tap_save(stationform_t *f)   { return stationform_tap(f, f->x + f->w - 10, buttons_y(f)); }
static stationform_result_t tap_cancel(stationform_t *f) { return stationform_tap(f, f->x + 10, buttons_y(f)); }

static void test_fit(void)
{
    stationform_t f;
    fit(&f);
    const int bottom = f.kb.y + KBD_ROWS * f.kb.key_h + f.row_h / 8 + f.row_h;
    CHECK(bottom <= gfx_h());
    CHECK(f.kb.y > buttons_y(&f));
    CHECK(f.x >= 0 && f.x + f.w <= gfx_w());
    stationform_draw(&f);       /* under ASan: inside the framebuffer */
}

static void test_typing(void)
{
    stationform_t f;
    fit(&f);
    CHECK(f.focus == 0);
    CHECK(type_str(&f, "x.org/Jazz-1?a=b"));
    CHECK(!strcmp(f.url, "x.org/Jazz-1?a=b"));
    CHECK(f.name[0] == '\0');

    /* no space in an address */
    type_str(&f, " ");
    CHECK(!strcmp(f.url, "x.org/Jazz-1?a=b"));

    tap_name(&f);
    CHECK(f.focus == 1);
    type_str(&f, " ");                         /* nor first in a name */
    CHECK(type_str(&f, "Night Jazz"));
    CHECK(!strcmp(f.name, "Night Jazz"));
    CHECK(!strcmp(f.url, "x.org/Jazz-1?a=b"));

    /* del */
    int x, y;
    CHECK(key_at(&f, KBD_DEL, &x, &y));
    stationform_tap(&f, x, y);
    CHECK(!strcmp(f.name, "Night Jaz"));
    stationform_draw(&f);

    tap_url(&f);
    CHECK(f.focus == 0);
    stationform_draw(&f);
}

static void test_save(void)
{
    stationform_t f;

    /* empty: nothing to save; the address is focused */
    fit(&f);
    tap_name(&f);
    CHECK(tap_save(&f) == STATIONFORM_REDRAW);
    CHECK(f.focus == 0);

    /* no scheme: https:// */
    fit(&f);
    type_str(&f, "x.org/j");
    tap_name(&f);
    type_str(&f, "Jazz");
    CHECK(tap_save(&f) == STATIONFORM_SAVE);
    CHECK(!strcmp(f.url, "https://x.org/j"));
    CHECK(!strcmp(f.name, "Jazz"));

    /* http:// kept, no name allowed */
    fit(&f);
    type_str(&f, "http://y.net/r.aac");
    CHECK(tap_save(&f) == STATIONFORM_SAVE);
    CHECK(!strcmp(f.url, "http://y.net/r.aac"));
    CHECK(f.name[0] == '\0');

    /* another scheme: refused, and says so */
    fit(&f);
    type_str(&f, "ftp://a.b/c");
    CHECK(tap_save(&f) == STATIONFORM_REDRAW);
    CHECK(f.note == STATIONFORM_NOTE_BAD_URL);
    stationform_draw(&f);
    type_str(&f, "d");                         /* typing clears the note */
    CHECK(f.note == STATIONFORM_NOTE_NONE);

    /* a name that would read as a directive */
    fit(&f);
    type_str(&f, "x.org/j");
    tap_name(&f);
    type_str(&f, "#EXT");
    CHECK(tap_save(&f) == STATIONFORM_REDRAW);
    CHECK(f.note == STATIONFORM_NOTE_BAD_NAME);
    CHECK(f.focus == 1);
    stationform_draw(&f);

    /* what Save hands on is what the file takes */
    fit(&f);
    type_str(&f, "x.org/j");
    tap_name(&f);
    type_str(&f, "A, B");
    CHECK(tap_save(&f) == STATIONFORM_SAVE);
    char entry[STATION_NAME_MAX + STATION_URL_MAX + 32];
    CHECK(station_entry(f.name, f.url, entry, sizeof entry) > 0);
    CHECK(!strcmp(entry, "#EXTINF:-1,A, B\nhttps://x.org/j\n"));

    /* an address as long as the field takes: no room for https:// */
    fit(&f);
    memset(f.url, 'a', sizeof f.url - 1);
    f.url[sizeof f.url - 1] = '\0';
    CHECK(tap_save(&f) == STATIONFORM_REDRAW);
    CHECK(f.note == STATIONFORM_NOTE_BAD_URL);
    stationform_draw(&f);       /* the box shows its end, in bounds */

    fit(&f);
    CHECK(tap_cancel(&f) == STATIONFORM_CLOSE);
}

int main(void)
{
    if (gfx_init(NULL, 720, 1280) != ESP_OK) {
        fprintf(stderr, "gfx_init failed\n");
        return 1;
    }
    test_fit();
    test_typing();
    test_save();
    gfx_set_rotation(1);
    test_fit();             /* landscape */
    test_typing();
    test_save();
    gfx_set_rotation(0);
    printf("stationform: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
