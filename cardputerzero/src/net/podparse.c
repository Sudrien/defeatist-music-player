/* SPDX-License-Identifier: MIT */
#include "podparse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "podauth.h"
#include "podfeeds.h"
#include "podrss.h"
#include "podpath.h"

/* src: chosen. The Tab5 keeps 60, for its memory. */
#define MAX_EPISODES 300
#define MAX_SHOWS PODFEEDS_MAX

static void give(const podep_t *e, int n, podparse_ep_cb cb, void *ctx)
{
    for (int i = 0; i < n; i++) {
        const podparse_ep_t p = { e[i].title, e[i].url, e[i].published, e[i].size, e[i].duration };
        cb(&p, ctx);
    }
}

int podparse_feed(const char *body, size_t n, char *title, size_t cap, podparse_ep_cb cb, void *ctx)
{
    podep_t *e = calloc(MAX_EPISODES + 1, sizeof *e);
    if (!e) return -1;
    podrss_info_t info;
    int got = podrss_parse(body, n, &info, e, MAX_EPISODES, &e[MAX_EPISODES]);
    snprintf(title, cap, "%s", info.title);
    give(e, got, cb, ctx);
    if (!got && !info.title[0]) got = -1;
    free(e);
    return got;
}

int podparse_index_episodes(const char *body, size_t n, podparse_ep_cb cb, void *ctx)
{
    if (!podauth_reply_ok(body, n)) return -1;
    podep_t *e = calloc(MAX_EPISODES, sizeof *e);
    if (!e) return -1;
    const int got = podeps_parse(body, n, e, MAX_EPISODES);
    give(e, got, cb, ctx);
    free(e);
    return got;
}

int podparse_index_shows(const char *body, size_t n, podparse_show_cb cb, void *ctx)
{
    if (!podauth_reply_ok(body, n)) return -1;
    podfeed_t *f = calloc(MAX_SHOWS, sizeof *f);
    if (!f) return -1;
    const int got = podfeeds_parse(body, n, f, MAX_SHOWS);
    for (int i = 0; i < got; i++) cb(f[i].id, f[i].title, ctx);
    free(f);
    return got;
}

bool podparse_sign(const char *key, const char *secret, int64_t now, char h[3][PODPARSE_HEADER])
{
    char date[PODAUTH_DATE], hex[PODAUTH_HEX];
    if (!podauth_sign(key, secret, now, date, hex)) return false;
    snprintf(h[0], PODPARSE_HEADER, "X-Auth-Key: %s", key);
    snprintf(h[1], PODPARSE_HEADER, "X-Auth-Date: %s", date);
    snprintf(h[2], PODPARSE_HEADER, "Authorization: %s", hex);
    return true;
}

bool podparse_key_ok(const char *key, const char *secret)
{
    return podauth_text_ok(key, PODAUTH_KEY_MAX) && podauth_text_ok(secret, PODAUTH_SECRET_MAX);
}

bool podparse_term(const char *term, char *encoded, size_t cap)
{
    return podfeeds_term_ok(term) && podfeeds_urlenc(term, encoded, cap);
}

bool podparse_feed_url_ok(const char *url) { return podfeeds_url_ok(url); }

void podparse_folder(const char *title, char out[PODPARSE_NAME]) { podpath_name(title, out, PODPARSE_NAME); }

void podparse_file(int64_t published, const char *title, char out[PODPARSE_NAME])
{
    podpath_base(published, title, out, PODPARSE_NAME);
}

const char *podparse_ext(const char *url, const char *type, char out[8])
{
    podpath_url_ext(url, out, 8);
    if (!out[0]) snprintf(out, 8, "%s", podpath_type_ext(type));
    if (!out[0]) snprintf(out, 8, "mp3");
    return out;
}

bool podparse_ext_ok(const char *ext) { return podpath_ext_ok(ext); }

bool podparse_link_read(const char *text, size_t n, int64_t *id, char *url, size_t url_cap, char *title, size_t cap)
{
    return podpath_link_parse_any(text, n, id, url, url_cap, title, cap);
}

bool podparse_link_write(int64_t id, const char *url, const char *title, char *out, size_t cap)
{
    const int n = id ? podpath_link_format(id, title, out, cap) : podpath_link_format_url(url, title, out, cap);
    return n > 0 && (size_t)n < cap;
}
