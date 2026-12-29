/*
 * serverform.c -- see serverform.h. The geometry is stationform's with one
 * field more, for which a row is a thirteenth of the height, not a twelfth.
 *
 * SPDX-License-Identifier: MIT
 */
#include "serverform.h"

#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "i18n.h"

static int gap(const serverform_t *f) { return f->row_h / 8; }
static int pitch(const serverform_t *f) { return f->row_h + gap(f); }
static int small(const serverform_t *f) { return f->scale > 1 ? f->scale - 1 : 1; }
static int note_step(const serverform_t *f) { return GFX_GLYPH_H(small(f)) + 4; }

static int label_w(const serverform_t *f) { return f->w * 30 / 100; }
static int field_y(const serverform_t *f, int i) { return f->y + (1 + i) * pitch(f); }
static int note_y(const serverform_t *f) { return field_y(f, SERVERFORM_FIELDS); }
static int buttons_y(const serverform_t *f) { return note_y(f) + 2 * note_step(f) + gap(f); }
static int button_w(const serverform_t *f) { return (f->w - gap(f)) / 2; }
static int kbd_y(const serverform_t *f) { return buttons_y(f) + pitch(f); }
static int space_y(const serverform_t *f) { return kbd_y(f) + KBD_ROWS * f->row_h + gap(f); }

static bool in(int x, int y, int bx, int by, int bw, int bh)
{
    return x >= bx && x < bx + bw && y >= by && y < by + bh;
}

void serverform_fit(serverform_t *f, int x, int y, int w, int h)
{
    int rh = h / 13;
    if (rh > 72) rh = 72;
    const int fw = w > 900 ? 900 : w;
    f->x = x + (w - fw) / 2;
    f->y = y;
    f->w = fw;
    f->h = h;
    f->row_h = rh;
    f->scale = rh >= 64 ? 3 : 2;
}

void serverform_begin(serverform_t *f)
{
    f->focus = SERVERFORM_ADDRESS;
    while (f->focus < SERVERFORM_PASSWORD && f->f[f->focus][0]) f->focus++;
    f->said = NULL;
    f->said_bad = false;
    f->kb = (kbd_t){ .x = f->x, .y = kbd_y(f), .w = f->w, .key_h = f->row_h, .scale = f->scale,
                     .key = f->key, .text = f->text, .on = f->on };
}

static void button(const serverform_t *f, int x, int y, int w, const char *label, uint16_t bg)
{
    gfx_fill_rect(x, y, w, f->row_h, bg);
    const int tw = gfx_text_w(label, f->scale);
    gfx_draw_text(x + (tw < w - 8 ? (w - tw) / 2 : 4), y + (f->row_h - GFX_GLYPH_H(f->scale)) / 2, label,
                  f->scale, w - 8, f->text);
}

/* The password is shown as it is typed, as a Wi-Fi network's is: there is
 * no other way to see what a key gave. When it is left, it is stars. */
static void field(const serverform_t *f, int i)
{
    const bool focus = f->focus == i;
    const int x = f->x + label_w(f), w = f->w - label_w(f), y = field_y(f, i), b = f->row_h >= 48 ? 3 : 2;
    gfx_fill_rect(x, y, w, f->row_h, focus ? f->go : f->edge);
    gfx_fill_rect(x + b, y + b, w - 2 * b, f->row_h - 2 * b, f->field);
    char shown[SERVERFORM_TEXT_MAX + 2];
    if (i == SERVERFORM_PASSWORD && !focus) {
        const size_t n = strlen(f->f[i]) < 12 ? strlen(f->f[i]) : 12;
        memset(shown, '*', n);
        shown[n] = '\0';
    } else {
        snprintf(shown, sizeof shown, "%s%s", f->f[i], focus ? "_" : "");
    }
    gfx_draw_text_tail(x + b + 10, y + (f->row_h - GFX_GLYPH_H(f->scale)) / 2, shown, f->scale, w - 2 * b - 20, f->text);
}

void serverform_draw(const serverform_t *f)
{
    gfx_fill_rect(f->x, f->y, f->w, f->h, f->bg);
    const int th = GFX_GLYPH_H(f->scale);
    gfx_draw_text(f->x, f->y + (f->row_h - th) / 2, _("Music server"), f->scale, f->w, f->text);
    const char *const label[SERVERFORM_FIELDS] = { _("Address"), _("User"), _("Password") };
    const char *const note[SERVERFORM_FIELDS] = {
        _("As 192.168.1.5:4533. A server of your own that speaks Subsonic, as Navidrome does."),
        _("Your user there."),
        _("Your password there. It is not kept, only a token made from it."),
    };
    for (int i = 0; i < SERVERFORM_FIELDS; i++) {
        gfx_draw_text(f->x, field_y(f, i) + (f->row_h - th) / 2, label[i], f->scale, label_w(f) - 8, f->text);
        field(f, i);
    }
    gfx_draw_para(f->x, note_y(f) + gap(f) / 2, f->said ? f->said : note[f->focus], small(f), f->w, note_step(f), 2,
                  f->said && f->said_bad ? f->bad : f->dim);
    const int bw = button_w(f), by = buttons_y(f);
    button(f, f->x, by, bw, _("Cancel"), f->key);
    button(f, f->x + f->w - bw, by, bw, _("Save"), f->go);
    kbd_draw(&f->kb);
    button(f, f->x + f->w / 4, space_y(f), f->w / 2, _("space"), f->key);
}

static void go(serverform_t *f, int field)
{
    f->focus = field;
    f->said = NULL;
    f->kb.shift = KBD_SHIFT_OFF;
    f->kb.symbols = false;
}

static serverform_result_t type(serverform_t *f, int ch)
{
    char *s = f->f[f->focus];
    f->said = NULL;
    if (ch == KBD_DEL) {
        if (s[0]) kbd_edit(s, SERVERFORM_TEXT_MAX, KBD_DEL);
        return SERVERFORM_REDRAW;
    }
    if (ch < 0x20 || ch > 0x7e || (ch == ' ' && (f->focus == SERVERFORM_ADDRESS || !s[0]))) return SERVERFORM_REDRAW;
    kbd_edit(s, SERVERFORM_TEXT_MAX, ch);
    return SERVERFORM_REDRAW;
}

serverform_result_t serverform_tap(serverform_t *f, int tx, int ty)
{
    const int bw = button_w(f), by = buttons_y(f);
    if (in(tx, ty, f->x, by, bw, f->row_h)) return SERVERFORM_CLOSE;
    if (in(tx, ty, f->x + f->w - bw, by, bw, f->row_h)) {
        for (int i = 0; i < SERVERFORM_FIELDS; i++) {
            if (f->f[i][0]) continue;
            go(f, i);
            return SERVERFORM_REDRAW;
        }
        return SERVERFORM_LOGIN;
    }
    const int k = kbd_hit(&f->kb, tx, ty);
    if (k == KBD_STATE) return SERVERFORM_REDRAW;
    if (k == KBD_DEL || k > 0) return type(f, k);
    if (in(tx, ty, f->x + f->w / 4, space_y(f), f->w / 2, f->row_h)) return type(f, ' ');
    for (int i = 0; i < SERVERFORM_FIELDS; i++) {
        if (i == f->focus || !in(tx, ty, f->x, field_y(f, i), f->w, f->row_h)) continue;
        go(f, i);
        return SERVERFORM_REDRAW;
    }
    return SERVERFORM_NONE;
}
