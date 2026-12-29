/*
 * serverformtest.c -- serverform.c (10033) on a host, under ASan, with
 * gfx.c and feckless_keyboard.c themselves: the form fits portrait and
 * landscape with its keyboard, typing goes where the focus is, Save goes to
 * what is empty first, and a password that is left is stars.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "serverform.h"

static int fails, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) { fails++; fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static void fit(serverform_t *f)
{
    memset(f, 0, sizeof *f);
    serverform_fit(f, 0, 0, gfx_w(), gfx_h());
    f->bg = 0x0000; f->field = 0x2222; f->key = 0x3333; f->text = 0xffff; f->dim = 0x7777;
    f->edge = 0x4444; f->go = 0x07e0; f->bad = 0xf800; f->on = 0x0410;
    serverform_begin(f);
}

static void key(serverform_t *f, int ch)
{
    for (int y = f->kb.y + 2; y < f->kb.y + KBD_ROWS * f->kb.key_h; y += f->kb.key_h / 2)
        for (int x = f->kb.x + 2; x < f->kb.x + f->kb.w; x += 4) {
            kbd_t k = f->kb;
            if (kbd_hit(&k, x, y) != ch) continue;
            CHECK(serverform_tap(f, x, y) == SERVERFORM_REDRAW);
            return;
        }
    CHECK(!"a key for it");
}

static serverform_result_t button(serverform_t *f, bool right)
{
    return serverform_tap(f, right ? f->x + f->w - 10 : f->x + 10, f->kb.y - f->row_h / 8 - f->row_h / 2);
}

static void run(void)
{
    serverform_t f;
    fit(&f);
    CHECK(f.kb.y + KBD_ROWS * f.kb.key_h + f.row_h / 8 + f.row_h <= gfx_h());
    CHECK(f.x >= 0 && f.x + f.w <= gfx_w());
    CHECK(f.focus == SERVERFORM_ADDRESS);
    serverform_draw(&f);

    const int space_y = f.kb.y + KBD_ROWS * f.kb.key_h + f.row_h / 8 + 2;
    key(&f, 'n'); key(&f, 'a'); key(&f, 's');
    serverform_tap(&f, f.x + f.w / 2, space_y);         /* none in an address */
    CHECK(!strcmp(f.f[SERVERFORM_ADDRESS], "nas"));
    CHECK(button(&f, true) == SERVERFORM_REDRAW && f.focus == SERVERFORM_USER);
    serverform_tap(&f, f.x + f.w / 2, space_y);         /* nor first in a name */
    key(&f, 'j'); key(&f, 'o');
    CHECK(button(&f, true) == SERVERFORM_REDRAW && f.focus == SERVERFORM_PASSWORD);
    key(&f, 'p');
    serverform_tap(&f, f.x + f.w / 2, space_y);
    key(&f, 'q'); key(&f, 'x'); key(&f, KBD_DEL);
    CHECK(!strcmp(f.f[SERVERFORM_USER], "jo") && !strcmp(f.f[SERVERFORM_PASSWORD], "p q"));
    CHECK(button(&f, true) == SERVERFORM_LOGIN);
    CHECK(button(&f, false) == SERVERFORM_CLOSE);

    f.said = "No.";
    f.said_bad = true;
    serverform_draw(&f);
    CHECK(serverform_tap(&f, f.x + f.w - 10, f.y + f.row_h + f.row_h / 8 + 4) == SERVERFORM_REDRAW);
    CHECK(f.focus == SERVERFORM_ADDRESS && !f.said);    /* a field tapped, and what was said is over */
    memset(f.f[SERVERFORM_PASSWORD], 'w', SERVERFORM_TEXT_MAX - 1);
    memset(f.f[SERVERFORM_ADDRESS], 'w', SERVERFORM_TEXT_MAX - 1);
    key(&f, 'w');                                       /* full: dropped */
    CHECK(strlen(f.f[SERVERFORM_ADDRESS]) == SERVERFORM_TEXT_MAX - 1);
    serverform_draw(&f);
    serverform_begin(&f);
    CHECK(f.focus == SERVERFORM_PASSWORD || !f.f[f.focus][0]);
}

int main(void)
{
    if (gfx_init((void *)1, 720, 1280) != ESP_OK) return 1;
    run();
    gfx_set_rotation(GFX_ROT_90);
    run();
    printf("serverformtest: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
