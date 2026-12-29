/*
 * musicdl.c -- see musicdl.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "musicdl.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_log.h"

#include "ethernet.h"           /* net_online() */
#include "feckless_fetch.h"
#include "musicsrv.h"
#include "netbudget.h"          /* NETBUDGET_PODDL: the same fetch, the same sockets */
#include "radiobrowser.h"       /* RADIOBROWSER_UA_FMT */

static const char *TAG = "tab5_musicdl";

typedef struct {
    char            id[MUSICSRV_ID_MAX];
    char            path[SONGPATH_MAX];
    int64_t         run;            /* the fetch's id while it runs */
    musicdl_state_t state;          /* NONE: a free place */
    uint32_t        seq;            /* the order they were asked for in */
} item_t;

static item_t   s_items[MUSICDL_MAX];       /* PSRAM, with main's statics */
static uint32_t s_seq, s_ended;
/* Not a podcast episode's id, which is above 0 (podrss.h, Podcast Index),
 * so that no list of those takes a song for one of its own. */
static int64_t  s_run;
static item_t  *s_now;
/* The callback's word, on the fetch's task: the reply is no recording. */
static volatile bool s_words;

static item_t *find(const char *path)
{
    for (int i = 0; i < MUSICDL_MAX; i++)
        if (s_items[i].state != MUSICDL_NONE && !strcmp(s_items[i].path, path)) return &s_items[i];
    return NULL;
}

bool musicdl_add(const char *id, const char *path)
{
    item_t *it = find(path);
    if (it && it->state != MUSICDL_FAILED) return true;
    for (int i = 0; i < MUSICDL_MAX && !it; i++)
        if (s_items[i].state == MUSICDL_NONE) it = &s_items[i];
    for (int i = 0; i < MUSICDL_MAX && !it; i++)
        if (s_items[i].state == MUSICDL_FAILED) it = &s_items[i];
    if (!it || strlen(path) >= sizeof(it->path) || strlen(id) >= sizeof(it->id)) return false;
    snprintf(it->id, sizeof(it->id), "%s", id);
    snprintf(it->path, sizeof(it->path), "%s", path);
    it->state = MUSICDL_WAITING;
    it->seq = ++s_seq;
    return true;
}

void musicdl_cancel(const char *path)
{
    item_t *it = find(path);
    if (!it) return;
    it->state = MUSICDL_NONE;
    if (it != s_now) return;
    s_now = NULL;
    feckless_fetch_cancel();
}

musicdl_state_t musicdl_state(const char *path, int *percent)
{
    if (percent) *percent = -1;
    const item_t *it = find(path);
    if (!it) return MUSICDL_NONE;
    if (percent && it == s_now) {
        int64_t id = 0, got = 0, total = 0;
        (void)feckless_fetch_state(&id, &got, &total, NULL, 0, NULL);
        if (id == it->run && total > 0) *percent = (int)(got * 100 / total);
    }
    return it->state;
}

uint32_t musicdl_ended(void) { return s_ended; }

bool musicdl_busy(void)
{
    for (int i = 0; i < MUSICDL_MAX; i++)
        if (s_items[i].state == MUSICDL_WAITING || s_items[i].state == MUSICDL_RUNNING) return true;
    return false;
}

/* A server's error is a 200 with XML or JSON in it (subsonic.h), and a
 * captive portal's a page: refused once it is in, which removes it. */
static bool on_event(feckless_fetch_ev_t *ev)
{
    if (ev->kind == FECKLESS_FETCH_EV_START) {
        s_words = false;
    } else if (ev->kind == FECKLESS_FETCH_EV_HEADERS) {
        static const char *const no[] = { "text/", "application/json", "application/xml" };
        for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); i++)
            if (ev->ctype && !strncasecmp(ev->ctype, no[i], strlen(no[i]))) s_words = true;
    } else if (ev->kind == FECKLESS_FETCH_EV_VERIFY) {
        return !s_words;
    }
    return true;
}

static bool start(item_t *it)
{
    static char url[FECKLESS_FETCH_URL_MAX], ua[64];
    const esp_app_desc_t *desc = esp_app_get_description();
    snprintf(ua, sizeof(ua), RADIOBROWSER_UA_FMT, desc && desc->version[0] ? desc->version : "0");
    if (!musicsrv_song_url(it->id, url, sizeof(url))) return false;
    it->run = --s_run;
    const feckless_fetch_opts_t o = {
        .url = url,
        .path = it->path,
        .conns = NETBUDGET_PODDL,
        .user_agent = ua,
        .cb = on_event,
        .id = it->run,
    };
    const bool ok = feckless_fetch_start(&o);
    memset(url, 0, sizeof(url));
    return ok;
}

void musicdl_poll(void)
{
    int64_t id = 0;
    const feckless_fetch_state_t st = feckless_fetch_state(&id, NULL, NULL, NULL, 0, NULL);
    if (s_now) {
        if (id == s_now->run && st == FECKLESS_FETCH_RUNNING) return;
        /* Paused or cancelled from the podcasts' side, it is not gone on
         * with by itself: that was somebody's word. */
        const bool done = id == s_now->run && st == FECKLESS_FETCH_DONE;
        if (!done) {
            char why[64];
            feckless_fetch_why(why, sizeof(why));
            ESP_LOGW(TAG, "%s: %s", s_now->path, s_words ? "the server sent words, not a song" : why);
        }
        s_now->state = done ? MUSICDL_NONE : MUSICDL_FAILED;
        s_now = NULL;
        s_ended++;
    }
    if (st == FECKLESS_FETCH_RUNNING || !net_online()) return;
    item_t *next = NULL;
    for (int i = 0; i < MUSICDL_MAX; i++)
        if (s_items[i].state == MUSICDL_WAITING && (!next || s_items[i].seq < next->seq)) next = &s_items[i];
    if (!next) return;
    if (start(next)) {
        next->state = MUSICDL_RUNNING;
        s_now = next;
    } else {
        next->state = MUSICDL_FAILED;
        s_ended++;
    }
}
