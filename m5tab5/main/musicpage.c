/*
 * musicpage.c -- see musicpage.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "musicpage.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "ethernet.h"           /* net_online() */
#include "gfx.h"
#include "i18n.h"
#include "musicdl.h"
#include "musicsrv.h"
#include "serverform.h"

static const char *TAG = "tab5_musicpage";

/* The chooser's (browser.c), so that this is the same place. */
#define C_BG        RGB(0x0C, 0x0C, 0x0C)
#define C_ROW       RGB(0x1A, 0x1A, 0x1A)
#define C_ROW_ALT   RGB(0x14, 0x14, 0x14)
#define C_TEXT      RGB(0xEE, 0xEE, 0xEE)
#define C_DIM       RGB(0x77, 0x77, 0x77)
#define C_FAINT     RGB(0x55, 0x55, 0x55)
#define C_DISABLED  RGB(0x44, 0x44, 0x44)
#define C_ACCENT    RGB(0xD1, 0x3B, 0x2C)
#define C_HAVE      RGB(0x3C, 0xB3, 0x71)
#define C_TAB_ON    RGB(0x22, 0x22, 0x22)
#define C_TAB_OFF   RGB(0x10, 0x10, 0x10)
#define C_BTN       RGB(0x26, 0x26, 0x26)
#define C_RULE      RGB(0x33, 0x33, 0x33)
#define TAB_H       (96)
#define PATH_H      (60)
#define LIST_TOP    (TAB_H + PATH_H)
#define FOOT_H      (120)
#define ROW_H       (88)
#define NAME_SCALE  (3)
#define LABEL_SCALE (2)
#define SCROLL_W    (16)
#define MARK_W      (150)       /* a year, a length, a percentage */

/* The levels, one opened from another. TOP's rows are its own; the others'
 * are musicsrv.c's, asked again on the way back, since it holds one list. */
typedef enum { TOP, ARTISTS, NEWEST, FOUND, ALBUMS, SONGS } kind_t;
enum { ROW_ARTISTS, ROW_NEWEST, ROW_SEARCH, ROW_LOGIN, TOP_ROWS };
typedef struct {
    kind_t kind;
    char   about[MUSICSRV_ID_MAX];      /* an id, or what was searched for */
    char   title[MUSICSRV_NAME_MAX];
    int    top;                         /* the first row that shows */
} level_t;
#define LEVELS 5

/* What is typed over the list: a login, or a search. */
typedef enum { LIST, LOGIN, SEARCH } mode_t_;

static char         s_mount[SONGPATH_MOUNT_MAX], s_label[24];
static level_t      s_level[LEVELS];
static int          s_depth;            /* the one that shows */
static mode_t_      s_mode;
static serverform_t s_form;
static bool         s_trying;
static kbd_t        s_kb;               /* the search's */
static char         s_term[MUSICSRV_ID_MAX];

static bool         s_dirty;
static uint32_t     s_seen_gen, s_seen_ended;
static int          s_seen_pct;
static uint32_t     s_spin;
static int          s_seen_w, s_seen_h;
static char         s_playing[512];
static char         s_path[SONGPATH_MAX];

/* Which of an album's songs are on the volume: looked for when the album
 * comes and when a song has, not at each draw. A bit each. */
static uint8_t      s_here[(MUSICSRV_ROWS_MAX + 7) / 8];
static musicsrv_row_t s_row;            /* 400 bytes: not on ui_task's stack */

static bool here(int i) { return s_here[i / 8] >> (i % 8) & 1; }
static level_t *now(void) { return &s_level[s_depth]; }

/* Song `i`'s row in s_row and its file in s_path. False if it has none. */
static bool song(int i)
{
    static char album[SONGPATH_ALBUM_MAX];
    (void)musicsrv_state(NULL, album, NULL);
    return musicsrv_row(i, &s_row) && s_row.kind == MUSICSRV_SONG && s_row.ext[0] &&
           songpath_full(s_mount, album, s_row.file, s_row.ext, s_path);
}

static void look_at_card(void)
{
    int n = 0;
    memset(s_here, 0, sizeof(s_here));
    if (now()->kind != SONGS || musicsrv_state(&n, NULL, NULL) != MUSICSRV_HERE) return;
    for (int i = 0; i < n; i++) {
        struct stat st;
        if (song(i) && stat(s_path, &st) == 0 && S_ISREG(st.st_mode)) s_here[i / 8] |= (uint8_t)(1u << (i % 8));
    }
}

static void ask(void)
{
    static const musicsrv_what_t what[] = {
        [ARTISTS] = MUSICSRV_ARTISTS, [NEWEST] = MUSICSRV_NEWEST, [FOUND] = MUSICSRV_SEARCH,
        [ALBUMS] = MUSICSRV_ALBUMS_OF, [SONGS] = MUSICSRV_SONGS_OF,
    };
    memset(s_here, 0, sizeof(s_here));
    if (now()->kind != TOP) musicsrv_ask(what[now()->kind], now()->about);
    s_dirty = true;
}

static void enter(kind_t kind, const char *about, const char *title)
{
    if (s_depth + 1 >= LEVELS) return;
    level_t *l = &s_level[++s_depth];
    l->kind = kind;
    l->top = 0;
    snprintf(l->about, sizeof(l->about), "%s", about);
    snprintf(l->title, sizeof(l->title), "%s", title);
    ask();
}

static void open_login(void)
{
    memset(&s_form, 0, sizeof(s_form));
    serverform_fit(&s_form, 0, 0, gfx_w(), gfx_h());
    s_form.bg = C_BG; s_form.field = C_TAB_OFF; s_form.key = C_BTN; s_form.text = C_TEXT; s_form.dim = C_DIM;
    s_form.edge = C_RULE; s_form.go = C_HAVE; s_form.bad = C_ACCENT; s_form.on = C_HAVE;
    (void)musicsrv_kept(s_form.f[SERVERFORM_ADDRESS], SERVERFORM_TEXT_MAX, s_form.f[SERVERFORM_USER], SERVERFORM_TEXT_MAX);
    serverform_begin(&s_form);
    s_mode = LOGIN;
    s_trying = false;
    s_dirty = true;
}

/* The keyboard along the foot, its rows the form's; the text above it. */
static void place_search(void)
{
    const int kh = gfx_h() / 13 > 72 ? 72 : gfx_h() / 13;
    const int w = gfx_w() > 900 ? 900 : gfx_w();
    s_kb = (kbd_t){ .x = (gfx_w() - w) / 2, .y = gfx_h() - FOOT_H - (KBD_ROWS + 1) * kh - 16, .w = w, .key_h = kh,
                    .scale = kh >= 64 ? 3 : 2, .key = C_BTN, .text = C_TEXT, .on = C_HAVE,
                    .layout = kbd_layout_for(i18n_lang_code(i18n_lang())) };
}

static void open_search(void)
{
    s_term[0] = '\0';
    place_search();
    s_mode = SEARCH;
    s_dirty = true;
}

void musicpage_open(const char *mount, const char *label)
{
    snprintf(s_mount, sizeof(s_mount), "%s", mount);
    snprintf(s_label, sizeof(s_label), "%s", label);
    s_depth = 0;
    s_level[0] = (level_t){ .kind = TOP };
    s_mode = LIST;
    s_seen_ended = musicdl_ended();
    s_seen_w = gfx_w();
    s_seen_h = gfx_h();
    s_dirty = true;
    if (!musicsrv_kept(NULL, 0, NULL, 0)) open_login();
    ESP_LOGI(TAG, "open, for %s", s_mount);
}

const char *musicpage_path(void) { return s_path; }

void musicpage_playing(const char *path)
{
    if (!strcmp(s_playing, path ? path : "")) return;
    snprintf(s_playing, sizeof(s_playing), "%s", path ? path : "");
    s_dirty = true;
}

/* ---- rows -------------------------------------------------------------- */

/* How many rows there are. An album's first is for all of its songs. */
static int row_count(void)
{
    int n = 0;
    if (now()->kind == TOP) return TOP_ROWS;
    if (musicsrv_state(&n, NULL, NULL) != MUSICSRV_HERE) return 0;
    return now()->kind == SONGS && n ? n + 1 : n;
}

static int rows_visible(void) { return (gfx_h() - FOOT_H - LIST_TOP) / ROW_H; }

/* An album's songs: how many are there, on their way, and still wanted. */
static void tally(int n, int *have, int *coming, int *missing)
{
    *have = *coming = *missing = 0;
    for (int i = 0; i < n; i++) {
        if (here(i)) { (*have)++; continue; }
        if (!song(i)) continue;
        const musicdl_state_t st = musicdl_state(s_path, NULL);
        if (st == MUSICDL_WAITING || st == MUSICDL_RUNNING) (*coming)++;
        else (*missing)++;
    }
}

static const char *top_row(int i)
{
    switch (i) {
    case ROW_ARTISTS: return _("Artists");
    case ROW_NEWEST:  return _("Newest albums");
    case ROW_SEARCH:  return _("Search");
    default:          return _("Address and user");
    }
}

static const char *status_line(void)
{
    static char line[96];
    const kind_t k = now()->kind;
    int n = 0;
    if (k == TOP) {
        snprintf(line, sizeof(line), _("songs are fetched to %s"), s_label);
        return line;
    }
    const musicsrv_state_t st = musicsrv_state(&n, NULL, NULL);
    if (st != MUSICSRV_HERE && !net_online()) return _("no network");
    switch (st) {
    case MUSICSRV_ASKING:  return _("asking the music server");
    case MUSICSRV_REFUSED: return _("the music server refused the user or the password");
    case MUSICSRV_NOT_ONE: return _("there is no music server at that address");
    case MUSICSRV_GONE:    return _("the music server no longer has it");
    case MUSICSRV_HERE:    break;
    default:               return _("the music server did not answer; UP, then try again");
    }
    if (!n) return _("nothing there");
    if (k != SONGS) return "";
    int have, coming, missing;
    tally(n, &have, &coming, &missing);
    snprintf(line, sizeof(line), _("%d of %d on %s"), have, have + coming + missing, s_label);
    return line;
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_button(int i, const char *label, bool on)
{
    const int bw = gfx_w() / 4, x = i * bw + 4, y = gfx_h() - FOOT_H + 8, w = bw - 8, h = FOOT_H - 16;
    gfx_fill_rect(x, y, w, h, on ? C_BTN : C_TAB_OFF);
    gfx_draw_text(x + (w - gfx_text_w(label, LABEL_SCALE)) / 2, y + (h - GFX_GLYPH_H(LABEL_SCALE)) / 2, label,
                  LABEL_SCALE, w - 8, on ? C_TEXT : C_DISABLED);
}

static void draw_head(const char *title, const char *line, bool spin)
{
    const int w = gfx_w();
    gfx_fill_rect(0, 0, w, TAB_H, C_TAB_ON);
    gfx_fill_rect(0, TAB_H - 5, w, 5, C_ACCENT);
    gfx_draw_text(24, (TAB_H - GFX_GLYPH_H(NAME_SCALE)) / 2, title, NAME_SCALE, w - 48, C_TEXT);
    const int r = GFX_GLYPH_H(LABEL_SCALE) / 2 + 4;
    gfx_draw_text(16, TAB_H + (PATH_H - GFX_GLYPH_H(LABEL_SCALE)) / 2, line, LABEL_SCALE, w - 32 - (spin ? 16 + 2 * r : 0), C_DIM);
    if (spin) gfx_draw_spinner(w - 16 - r, TAB_H + PATH_H / 2, r, (uint32_t)(esp_timer_get_time() / 1000), C_TEXT, C_FAINT);
    gfx_fill_rect(0, LIST_TOP - 2, w, 2, C_RULE);
}

static void draw_row(int i, int y, uint16_t bg)
{
    static char name[MUSICSRV_NAME_MAX];
    const int w = gfx_w(), ty = y + (ROW_H - GFX_GLYPH_H(NAME_SCALE)) / 2;
    char mark[24] = "";
    uint16_t c = C_TEXT, mc = C_DIM;
    bool arrow = true;
    int pct = -1;
    name[0] = '\0';
    if (now()->kind == TOP) {
        snprintf(name, sizeof(name), "%s", top_row(i));
    } else if (now()->kind != SONGS) {
        if (!musicsrv_row(i, &s_row)) return;
        snprintf(name, sizeof(name), "%s", s_row.name);
        if (s_row.number) snprintf(mark, sizeof(mark), "%d", s_row.number);
    } else if (i == 0) {
        int n = 0, have, coming, missing;
        (void)musicsrv_state(&n, NULL, NULL);
        tally(n, &have, &coming, &missing);
        snprintf(name, sizeof(name), "%s", coming ? _("Stop fetching") : missing ? _("Fetch all") : _("Play all"));
        c = C_HAVE;
        arrow = !coming && !missing;
    } else {
        const bool plays = song(i - 1);
        snprintf(name, sizeof(name), "%s", s_row.name);
        arrow = false;
        snprintf(mark, sizeof(mark), "%d:%02d", s_row.number / 60, s_row.number % 60);
        if (!s_row.number) mark[0] = '\0';
        if (!plays) {
            snprintf(mark, sizeof(mark), "%s", s_row.ext[0] ? "" : same("-"));
            c = C_DISABLED;
        } else if (here(i - 1)) {
            mc = C_HAVE;
            if (!strcmp(s_playing, s_path)) c = C_ACCENT;
        } else {
            switch (musicdl_state(s_path, &pct)) {
            case MUSICDL_WAITING: snprintf(mark, sizeof(mark), "%s", same("...")); break;
            case MUSICDL_RUNNING:
                mc = C_ACCENT;
                if (pct >= 0) snprintf(mark, sizeof(mark), "%d%%", pct);
                else          snprintf(mark, sizeof(mark), "%s", same("..."));
                break;
            case MUSICDL_FAILED:  snprintf(mark, sizeof(mark), "%s", same("!")); mc = C_ACCENT; break;
            default: c = C_DIM; break;                                      /* not on the volume */
            }
        }
    }
    gfx_fill_rect(0, y, w, ROW_H, bg);
    if (pct >= 0) {                     /* the chooser's bar, for an episode */
        gfx_fill_rect(0, y + ROW_H - 5, w, 5, C_FAINT);
        gfx_fill_rect(0, y + ROW_H - 5, w * pct / 100, 5, C_ACCENT);
    }
    const int right = w - SCROLL_W - 16;
    int room = right - 24;
    if (mark[0]) {
        const int mw = gfx_text_w(mark, LABEL_SCALE);
        gfx_draw_text(right - mw, y + (ROW_H - GFX_GLYPH_H(LABEL_SCALE)) / 2, mark, LABEL_SCALE, MARK_W, mc);
        room -= mw + 24;
    } else if (arrow) {
        const int cx = right - 12, cy = y + ROW_H / 2;
        const int tri[] = { cx, cy - 12, cx, cy + 12, cx + 12, cy };
        gfx_fill_poly(tri, 3, C_DIM);
        room -= 48;
    }
    gfx_draw_text(24, ty, name, NAME_SCALE, room, c);
}

static void draw_list(void)
{
    const int w = gfx_w(), rows = rows_visible(), n = row_count();
    level_t *l = now();
    if (l->top > n - rows) l->top = n > rows ? n - rows : 0;
    draw_head(l->title[0] ? l->title : _("Music server"), status_line(),
              l->kind != TOP && musicsrv_state(NULL, NULL, NULL) == MUSICSRV_ASKING);
    for (int r = 0; r < rows && l->top + r < n; r++) draw_row(l->top + r, LIST_TOP + r * ROW_H, r & 1 ? C_ROW_ALT : C_ROW);
    if (n > rows) {                     /* where it is; the buttons move it */
        const int h = rows * ROW_H, bar = h * rows / n < 48 ? 48 : h * rows / n;
        gfx_fill_rect(w - SCROLL_W, LIST_TOP, SCROLL_W, h, C_ROW);
        gfx_fill_rect(w - SCROLL_W, LIST_TOP + (h - bar) * l->top / (n - rows), SCROLL_W, bar, C_DIM);
    }
    gfx_fill_rect(0, gfx_h() - FOOT_H, w, 2, C_RULE);
    draw_button(0, _("UP"), true);
    draw_button(1, _("UP^"), l->top > 0);
    draw_button(2, _("DN"), l->top + rows < n);
    draw_button(3, same("X"), true);
}

static void draw_search(void)
{
    const int w = gfx_w();
    draw_head(_("Search"), _("An artist or an album"), false);
    char shown[sizeof(s_term) + 2];
    snprintf(shown, sizeof(shown), "%s_", s_term);
    gfx_draw_text_tail(s_kb.x + 24, LIST_TOP + 40, shown, NAME_SCALE, s_kb.w - 48, C_TEXT);
    kbd_draw(&s_kb);
    const int sy = s_kb.y + kbd_h(&s_kb) + 8;
    gfx_fill_rect(s_kb.x + s_kb.w / 4, sy, s_kb.w / 2, s_kb.key_h, C_BTN);
    const char *sp = _("space");
    gfx_draw_text(w / 2 - gfx_text_w(sp, LABEL_SCALE) / 2, sy + (s_kb.key_h - GFX_GLYPH_H(LABEL_SCALE)) / 2, sp,
                  LABEL_SCALE, s_kb.w / 2, C_TEXT);
    draw_button(0, _("UP"), true);
    draw_button(3, _("Search"), s_term[0] != '\0');
}

/* What has changed since the last pass. */
static void look(void)
{
    uint32_t gen = 0;
    const musicsrv_state_t st = musicsrv_state(NULL, NULL, &gen);
    if (gen != s_seen_gen) {
        s_seen_gen = gen;
        s_dirty = true;
        if (s_mode == LOGIN && s_trying && st != MUSICSRV_ASKING) {
            s_trying = false;
            s_form.said_bad = true;
            s_form.said = st == MUSICSRV_REFUSED ? _("The server refused the user or the password.")
                        : st == MUSICSRV_NOT_ONE ? _("There is no music server at that address.")
                        : st == MUSICSRV_FAILED  ? _("It could not be kept.")
                                                 : _("No answer. Is the network up, and the address right?");
            if (st == MUSICSRV_HERE) {
                memset(&s_form, 0, sizeof(s_form));      /* the password was in it */
                s_mode = LIST;
                s_depth = 0;
            }
        }
        look_at_card();
    }
    if (musicdl_ended() != s_seen_ended) {
        s_seen_ended = musicdl_ended();
        look_at_card();
        s_dirty = true;
    }
    if (gfx_w() != s_seen_w || gfx_h() != s_seen_h) {   /* turned */
        s_seen_w = gfx_w();
        s_seen_h = gfx_h();
        if (s_mode == SEARCH) place_search();
        if (s_mode == LOGIN) {
            serverform_fit(&s_form, 0, 0, gfx_w(), gfx_h());
            serverform_begin(&s_form);
        }
        s_dirty = true;
    }
    if (s_mode != LIST || now()->kind == TOP) return;
    if (st == MUSICSRV_ASKING) {
        const uint32_t step = (uint32_t)(esp_timer_get_time() / 100000);
        if (step != s_spin) s_dirty = true;
        s_spin = step;
    } else if (now()->kind == SONGS && musicdl_busy()) {        /* the percentage */
        int sum = 0, n = 0, pct = -1;
        (void)musicsrv_state(&n, NULL, NULL);
        for (int r = 0; r < rows_visible(); r++) {
            const int i = now()->top + r - 1;
            if (i < 0 || i >= n || here(i) || !song(i)) continue;
            sum = sum * 7 + (int)musicdl_state(s_path, &pct) * 1000 + pct;
        }
        if (sum != s_seen_pct) s_dirty = true;
        s_seen_pct = sum;
    }
}

bool musicpage_draw(void)
{
    look();
    if (!s_dirty) return false;
    s_dirty = false;
    gfx_fill_rect(0, 0, gfx_w(), gfx_h(), C_BG);
    if (s_mode == LOGIN)       serverform_draw(&s_form);
    else if (s_mode == SEARCH) draw_search();
    else                       draw_list();
    gfx_blit(0, gfx_h());
    return true;
}

/* ---- taps --------------------------------------------------------------- */

static musicpage_result_t tap_login(int x, int y)
{
    switch (serverform_tap(&s_form, x, y)) {
    case SERVERFORM_NONE:
        return MUSICPAGE_NONE;
    case SERVERFORM_CLOSE:
        memset(&s_form, 0, sizeof(s_form));
        s_mode = LIST;
        s_dirty = true;
        return musicsrv_kept(NULL, 0, NULL, 0) ? MUSICPAGE_NONE : MUSICPAGE_CLOSE;
    case SERVERFORM_LOGIN:
        s_form.said_bad = true;
        if (!net_online()) {
            s_form.said = _("No answer. Is the network up, and the address right?");
        } else if (musicsrv_login(s_form.f[SERVERFORM_ADDRESS], s_form.f[SERVERFORM_USER], s_form.f[SERVERFORM_PASSWORD])) {
            s_trying = true;
            s_form.said_bad = false;
            s_form.said = _("Asking the server...");
        } else {
            s_form.said = _("There is no music server at that address.");
        }
        break;
    case SERVERFORM_REDRAW:
        s_trying = false;               /* what is typed now was not tried */
        break;
    }
    s_dirty = true;
    return MUSICPAGE_NONE;
}

static void tap_search(int x, int y)
{
    const int sy = s_kb.y + kbd_h(&s_kb) + 8;
    s_dirty = true;
    if (y >= gfx_h() - FOOT_H) {
        const int b = x / (gfx_w() / 4);
        if (b == 0) s_mode = LIST;
        if (b < 3) return;
        size_t n = strlen(s_term);
        while (n && s_term[n - 1] == ' ') s_term[--n] = '\0';
        if (!n) return;
        s_mode = LIST;
        enter(FOUND, s_term, s_term);
        return;
    }
    if (y >= sy && y < sy + s_kb.key_h && x >= s_kb.x + s_kb.w / 4 && x < s_kb.x + s_kb.w * 3 / 4) {
        if (s_term[0]) kbd_edit(s_term, sizeof(s_term), ' ');
        return;
    }
    const int k = kbd_hit(&s_kb, x, y);
    if (k != KBD_NONE && k != KBD_STATE) kbd_type(&s_kb, s_term, sizeof(s_term), k);
}

static musicpage_result_t tap_songs(int i)
{
    int n = 0, have, coming, missing;
    (void)musicsrv_state(&n, NULL, NULL);
    look_at_card();
    if (i > 0) {
        if (!song(i - 1)) return MUSICPAGE_NONE;
        if (here(i - 1)) return MUSICPAGE_PLAY;
        const musicdl_state_t st = musicdl_state(s_path, NULL);
        if (st == MUSICDL_WAITING || st == MUSICDL_RUNNING) musicdl_cancel(s_path);
        else if (!musicdl_add(s_row.id, s_path)) ESP_LOGW(TAG, "the queue is full");
        return MUSICPAGE_NONE;
    }
    tally(n, &have, &coming, &missing);
    for (int k = 0; k < n; k++) {
        if (!coming && !missing && here(k) && song(k)) return MUSICPAGE_PLAY;
        if (here(k) || !song(k)) continue;
        if (coming) musicdl_cancel(s_path);
        else if (!musicdl_add(s_row.id, s_path)) break;
    }
    return MUSICPAGE_NONE;
}

musicpage_result_t musicpage_tap(int x, int y)
{
    if (s_mode == LOGIN) return tap_login(x, y);
    if (s_mode == SEARCH) {
        tap_search(x, y);
        return MUSICPAGE_NONE;
    }
    level_t *l = now();
    const int rows = rows_visible(), n = row_count();
    if (y >= gfx_h() - FOOT_H) {
        s_dirty = true;
        switch (x / (gfx_w() / 4)) {
        case 0:
            if (!s_depth) return MUSICPAGE_CLOSE;
            s_depth--;
            ask();
            break;
        case 1: l->top = l->top > rows ? l->top - rows : 0; break;
        case 2: if (l->top + rows < n) l->top += rows; break;
        default: return MUSICPAGE_QUIT;
        }
        return MUSICPAGE_NONE;
    }
    const int i = l->top + (y - LIST_TOP) / ROW_H;
    if (y < LIST_TOP || (y - LIST_TOP) / ROW_H >= rows || i >= n) return MUSICPAGE_NONE;
    s_dirty = true;
    if (l->kind == TOP) {
        switch (i) {
        case ROW_ARTISTS: enter(ARTISTS, "", _("Artists")); break;
        case ROW_NEWEST:  enter(NEWEST, "", _("Newest albums")); break;
        case ROW_SEARCH:  open_search(); break;
        default:          open_login(); break;
        }
    } else if (l->kind == SONGS) {
        return tap_songs(i);
    } else if (musicsrv_row(i, &s_row)) {
        static char id[MUSICSRV_ID_MAX], name[MUSICSRV_NAME_MAX];
        memcpy(id, s_row.id, sizeof(id));
        memcpy(name, s_row.name, sizeof(name));
        enter(s_row.kind == MUSICSRV_ARTIST ? ALBUMS : SONGS, id, name);
    }
    return MUSICPAGE_NONE;
}
