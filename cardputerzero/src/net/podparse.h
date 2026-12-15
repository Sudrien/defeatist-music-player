/*
 * podparse.h -- the Tab5's podcast headers, by way of C: podauth.h,
 * podfeeds.h, podeps.h, podrss.h and podpath.h, which C++ does not take.
 * No rule of theirs is repeated here.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *title, *url;
    int64_t published, size;        /* unix seconds, bytes; 0: not said */
    int duration;                   /* seconds; 0: not said */
} podparse_ep_t;
typedef void (*podparse_ep_cb)(const podparse_ep_t *e, void *ctx);
typedef void (*podparse_show_cb)(int64_t id, const char *title, void *ctx);

/* A podcast's own feed: how many episodes, newest first, or -1 if it is
 * not one. `title` is the podcast's. */
int podparse_feed(const char *body, size_t n, char *title, size_t cap, podparse_ep_cb cb, void *ctx);
/* Podcast Index's episodes, and its podcasts; -1 if it is not an answer. */
int podparse_index_episodes(const char *body, size_t n, podparse_ep_cb cb, void *ctx);
int podparse_index_shows(const char *body, size_t n, podparse_show_cb cb, void *ctx);

/* Its three headers for a request made at `now`, into h[0..2]. */
#define PODPARSE_HEADER 160
bool podparse_sign(const char *key, const char *secret, int64_t now, char h[3][PODPARSE_HEADER]);
bool podparse_key_ok(const char *key, const char *secret);
bool podparse_term(const char *term, char *encoded, size_t cap);
bool podparse_feed_url_ok(const char *url);

/* podpath.h's names: a podcast's folder; an episode's file, which wants
 * an extension, from the URL, else the Content-Type, else mp3. */
#define PODPARSE_NAME 128
void podparse_folder(const char *title, char out[PODPARSE_NAME]);
void podparse_file(int64_t published, const char *title, char out[PODPARSE_NAME]);
const char *podparse_ext(const char *url, const char *type, char out[8]);
bool podparse_ext_ok(const char *ext);

/* ".podcast": the index's id, or 0 and the feed's address. */
bool podparse_link_read(const char *text, size_t n, int64_t *id, char *url, size_t url_cap, char *title, size_t cap);
bool podparse_link_write(int64_t id, const char *url, const char *title, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
