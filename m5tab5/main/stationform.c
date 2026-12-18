/*
 * stationform.c -- see stationform.h. The geometry is netform's ENTER
 * page, so the two forms put the keyboard in the same place.
 *
 * SPDX-License-Identifier: MIT
 */
#include "stationform.h"

#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "i18n.h"

static int gap(const stationform_t *f) { return f->row_h / 8; }
static int pitch(const stationform_t *f) { return f->row_h + gap(f); }
static int small(const stationform_t *f) { return f->scale > 1 ? f->scale - 1 : 1; }
static int note_step(const stationform_t *f) { return GFX_GLYPH_H(small(f)) + 4; }
static int note_h(const stationform_t *f) { return 2 * note_step(f) + gap(f); }

static int label_w(const stationform_t *f) { return f->w * 30 / 100; }  /* netform's */
static int field_x(const stationform_t *f) { return f->x + label_w(f); }
static int field_w(const stationform_t *f) { return f->w - label_w(f); }
static int url_y(const stationform_t *f) { return f->y + pitch(f); }
static int name_y(const stationform_t *f) { return url_y(f) + pitch(f); }
static int note_y(const stationform_t *f) { return name_y(f) + pitch(f); }
static int buttons_y(const stationform_t *f) { return note_y(f) + note_h(f); }
static int button_w(const stationform_t *f) { return (f->w - gap(f)) / 2; }
static int kbd_y(const stationform_t *f) { return buttons_y(f) + pitch(f); }
static int space_y(const stationform_t *f) { return kbd_y(f) + KBD_ROWS * f->row_h + gap(f); }

static bool in(int x, int y, int bx, int by, int bw, int bh)
{
    return x >= bx && x < bx + bw && y >= by && y < by + bh;
}

void stationform_fit(stationform_t *f, int x, int y, int w, int h)
{
    int rh = h / 12;            /* netform_fit()'s */
    if (rh > 72) rh = 72;
    const int fw = w > 900 ? 900 : w;
    f->x = x + (w - fw) / 2;
    f->y = y;
    f->w = fw;
    f->h = h;
    f->row_h = rh;
    f->scale = rh >= 64 ? 3 : 2;
}

void stationform_begin(stationform_t *f)
{
    f->url[0] = '\0';
    f->name[0] = '\0';
    f->focus = 0;
    f->note = STATIONFORM_NOTE_NONE;
    f->kb = (kbd_t){ .x = f->x, .y = kbd_y(f), .w = f->w, .key_h = f->row_h, .scale = f->scale,
                     .key = f->key, .text = f->text, .on = f->on };
}

/* ---- drawing ----------------------------------------------------------- */

static void button(const stationform_t *f, int x, int y, int w, const char *label, uint16_t bg)
{
    gfx_fill_rect(x, y, w, f->row_h, bg);
    const int tw = gfx_text_w(label, f->scale);
    gfx_draw_text(x + (tw < w - 8 ? (w - tw) / 2 : 4), y + (f->row_h - GFX_GLYPH_H(f->scale)) / 2, label,
                  f->scale, w - 8, f->text);
}

/* A field's box, its edge lit when focused, its text from the end -- an
 * address is longer than the box, and its end is what is being typed. */
static void box(const stationform_t *f, int y, const char *s, bool focus)
{
    const int x = field_x(f), w = field_w(f), b = f->row_h >= 48 ? 3 : 2;
    gfx_fill_rect(x, y, w, f->row_h, focus ? f->go : f->edge);
    gfx_fill_rect(x + b, y + b, w - 2 * b, f->row_h - 2 * b, f->field);
    char shown[STATION_URL_MAX + 2];
    snprintf(shown, sizeof shown, "%s%s", s, focus ? "_" : "");
    gfx_draw_text_tail(x + b + 10, y + (f->row_h - GFX_GLYPH_H(f->scale)) / 2, shown, f->scale,
                       w - 2 * b - 20, f->text);
}

void stationform_draw(const stationform_t *f)
{
    gfx_fill_rect(f->x, f->y, f->w, f->h, f->bg);
    const int th = GFX_GLYPH_H(f->scale);
    gfx_draw_text(f->x, f->y + (f->row_h - th) / 2, _("Add a station"), f->scale, f->w, f->text);

    gfx_draw_text(f->x, url_y(f) + (f->row_h - th) / 2, _("Address"), f->scale, label_w(f) - 8, f->text);
    box(f, url_y(f), f->url, f->focus == 0);
    gfx_draw_text(f->x, name_y(f) + (f->row_h - th) / 2, _("Name"), f->scale, label_w(f) - 8, f->text);
    box(f, name_y(f), f->name, f->focus == 1);

    const char *msg;
    uint16_t c = f->bad;
    switch (f->note) {
    case STATIONFORM_NOTE_BAD_URL:  msg = _("Only an http:// or https:// address, with no spaces."); break;
    case STATIONFORM_NOTE_BAD_NAME: msg = _("A station's name cannot start with #."); break;
    default:
        c = f->dim;
        msg = f->focus == 0 ? _("The stream's address. Without http://, it is https://.")
                            : _("A name for the list, or none for the address's host.");
        break;
    }
    gfx_draw_para(f->x, note_y(f) + gap(f) / 2, msg, small(f), f->w, note_step(f), 2, c);

    const int bw = button_w(f), by = buttons_y(f);
    button(f, f->x, by, bw, _("Cancel"), f->key);
    button(f, f->x + f->w - bw, by, bw, _("Save"), f->go);
    kbd_draw(&f->kb);
    button(f, f->x + f->w / 4, space_y(f), f->w / 2, _("space"), f->key);
}

/* ---- taps --------------------------------------------------------------- */

static stationform_result_t type(stationform_t *f, int ch)
{
    char *s = f->focus == 0 ? f->url : f->name;
    const size_t cap = f->focus == 0 ? sizeof f->url : sizeof f->name;
    f->note = STATIONFORM_NOTE_NONE;
    if (ch == KBD_DEL) {
        if (s[0]) kbd_edit(s, cap, KBD_DEL);
        return STATIONFORM_REDRAW;
    }
    if (ch < 0x20 || ch > 0x7e) return STATIONFORM_NONE;
    if (ch == ' ' && (f->focus == 0 || !s[0])) return STATIONFORM_NONE;     /* none in an address, nor first */
    kbd_edit(s, cap, ch);       /* drops it when full */
    return STATIONFORM_REDRAW;
}

static void trim_end(char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = '\0';
}

static stationform_result_t save(stationform_t *f)
{
    trim_end(f->name);
    if (!f->url[0]) {
        f->focus = 0;
        return STATIONFORM_REDRAW;
    }
    if (!strstr(f->url, "://")) {
        char with[sizeof f->url];
        const int n = snprintf(with, sizeof with, "https://%s", f->url);
        if (n < 0 || (size_t)n >= sizeof with) {
            f->note = STATIONFORM_NOTE_BAD_URL;
            f->focus = 0;
            return STATIONFORM_REDRAW;
        }
        memcpy(f->url, with, (size_t)n + 1);
    }
    if (!station_url_writable(f->url)) {
        f->note = STATIONFORM_NOTE_BAD_URL;
        f->focus = 0;
        return STATIONFORM_REDRAW;
    }
    if (f->name[0] && !station_name_ok(f->name)) {
        f->note = STATIONFORM_NOTE_BAD_NAME;
        f->focus = 1;
        return STATIONFORM_REDRAW;
    }
    f->note = STATIONFORM_NOTE_NONE;
    return STATIONFORM_SAVE;
}

stationform_result_t stationform_tap(stationform_t *f, int tx, int ty)
{
    const int bw = button_w(f), by = buttons_y(f);
    if (in(tx, ty, f->x, by, bw, f->row_h)) return STATIONFORM_CLOSE;
    if (in(tx, ty, f->x + f->w - bw, by, bw, f->row_h)) return save(f);
    const int k = kbd_hit(&f->kb, tx, ty);
    if (k == KBD_STATE) return STATIONFORM_REDRAW;
    if (k == KBD_DEL || k > 0) {
        const stationform_result_t r = type(f, k);
        return r == STATIONFORM_NONE ? STATIONFORM_REDRAW : r;      /* a shift used up */
    }
    if (in(tx, ty, f->x + f->w / 4, space_y(f), f->w / 2, f->row_h)) {
        const stationform_result_t r = type(f, ' ');
        return r;
    }
    const int want = in(tx, ty, f->x, url_y(f), f->w, f->row_h)  ? 0
                   : in(tx, ty, f->x, name_y(f), f->w, f->row_h) ? 1 : -1;
    if (want >= 0 && want != f->focus) {
        f->focus = want;
        f->note = STATIONFORM_NOTE_NONE;
        f->kb.shift = KBD_SHIFT_OFF;
        f->kb.symbols = false;
        return STATIONFORM_REDRAW;
    }
    return STATIONFORM_NONE;
}
