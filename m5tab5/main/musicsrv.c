/*
 * musicsrv.c -- see musicsrv.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "musicsrv.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_handler.h"

#include "decoder.h"            /* decoder_supports() */
#include "nvsns.h"
#include "radiobrowser.h"       /* RADIOBROWSER_UA_FMT: the same name */
#include "subsonic.h"

static const char *TAG = "tab5_music";

/* In DEFEATIST_NVS_NS, beside nvsns.h's list. */
#define NVS_KEY_BASE    "ms_base"
#define NVS_KEY_USER    "ms_user"
#define NVS_KEY_TOKEN   "ms_token"
#define NVS_KEY_SALT    "ms_salt"

#define MS_USER_MAX     64
#define MS_URL_MAX      1024            /* FECKLESS_FETCH_URL_MAX */
#define MS_TIMEOUT_MS   10000
/* podindex.c's PI_STACK, for its reasons: a TLS handshake, and NVS writes
 * want internal RAM. It is there only while something is asked. The mark
 * is logged, NOT yet measured on a board. */
#define MS_STACK        8192
/* An answer, in PSRAM while it is read. Navidrome says half a kilobyte of
 * an artist. It begins at the first and doubles. */
#define MS_BODY_FIRST   (64 * 1024)
#define MS_BODY_MAX     (4 * 1024 * 1024)

typedef struct {
    char base[SUBSONIC_BASE_MAX], user[MS_USER_MAX], token[SUBSONIC_HEX], salt[SUBSONIC_HEX];
} login_t;

static SemaphoreHandle_t s_mu;
static login_t           s_login;       /* one that works, or base "" */
static login_t           s_try;         /* musicsrv_login()'s */

static bool              s_busy;        /* the task is there */
static bool              s_wanted;      /* and has this to ask */
static musicsrv_what_t   s_what;
static char              s_about[MUSICSRV_ID_MAX];

static musicsrv_state_t  s_state;
static uint32_t          s_gen;
static musicsrv_row_t   *s_rows;        /* PSRAM */
static int               s_n;
static char              s_album[SONGPATH_ALBUM_MAX];

static void lock(void)   { xSemaphoreTake(s_mu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mu); }

static bool load(const char *key, char *out, size_t cap)
{
    size_t n = cap;
    return nvsh_get_str(DEFEATIST_NVS_NS, key, out, &n) == ESP_OK && out[0];
}

void musicsrv_init(void)
{
    s_mu = xSemaphoreCreateMutex();
    if (load(NVS_KEY_BASE, s_login.base, sizeof(s_login.base)) && load(NVS_KEY_USER, s_login.user, sizeof(s_login.user)) &&
        load(NVS_KEY_TOKEN, s_login.token, sizeof(s_login.token)) && load(NVS_KEY_SALT, s_login.salt, sizeof(s_login.salt)))
        ESP_LOGI(TAG, "a music server is kept");
    else
        memset(&s_login, 0, sizeof(s_login));
}

/* The token goes first and comes last, so that a cut between leaves one
 * with no token (podindex.c, 8064): musicsrv_init() wants all four. */
static bool save(const login_t *l)
{
    (void)nvsh_erase_key(DEFEATIST_NVS_NS, NVS_KEY_TOKEN);
    return nvsh_set_str(DEFEATIST_NVS_NS, NVS_KEY_BASE, l->base) == ESP_OK &&
           nvsh_set_str(DEFEATIST_NVS_NS, NVS_KEY_USER, l->user) == ESP_OK &&
           nvsh_set_str(DEFEATIST_NVS_NS, NVS_KEY_SALT, l->salt) == ESP_OK &&
           nvsh_set_str(DEFEATIST_NVS_NS, NVS_KEY_TOKEN, l->token) == ESP_OK;
}

bool musicsrv_kept(char *base, size_t base_size, char *user, size_t user_size)
{
    lock();
    const bool kept = s_login.base[0] != '\0';
    if (base && base_size) snprintf(base, base_size, "%s", s_login.base);
    if (user && user_size) snprintf(user, user_size, "%s", s_login.user);
    unlock();
    return kept;
}

/* One GET. The status, 0 for no connection; the body, NUL-ended, in
 * *body, PSRAM and the caller's to free, when it is a 200. */
static int get(const char *url, char **body, size_t *got)
{
    *body = NULL;
    *got = 0;
    const esp_app_desc_t *desc = esp_app_get_description();
    char ua[64];
    snprintf(ua, sizeof(ua), RADIOBROWSER_UA_FMT, desc && desc->version[0] ? desc->version : "0");
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = MS_TIMEOUT_MS,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,         /* the request line has the url in it */
        .user_agent = ua,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return 0;
    int status = 0;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        esp_http_client_fetch_headers(c);
        status = esp_http_client_get_status_code(c);
        size_t cap = MS_BODY_FIRST;
        char *b = status == 200 ? heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        while (b) {
            if (*got + 1 >= cap) {
                char *more = cap < MS_BODY_MAX ? heap_caps_realloc(b, cap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
                if (!more) {
                    ESP_LOGW(TAG, "the answer is cut at %u bytes", (unsigned)*got);
                    break;
                }
                b = more;
                cap *= 2;
            }
            const int n = esp_http_client_read(c, b + *got, (int)(cap - *got - 1));
            if (n < 0) {                /* half an answer is none */
                free(b);
                b = NULL;
                status = 0;
            }
            if (n <= 0) break;
            *got += (size_t)n;
        }
        if (b) b[*got] = '\0';
        *body = b;
        esp_http_client_close(c);
    }
    esp_http_client_cleanup(c);
    return status;
}

static bool url_for(const login_t *l, musicsrv_what_t what, const char *about, char *url)
{
    static const struct { const char *method, *name, *more; } ask[] = {
        [MUSICSRV_HELLO]     = { "ping", NULL, "" },
        [MUSICSRV_ARTISTS]   = { "getArtists", NULL, "" },
        [MUSICSRV_ALBUMS_OF] = { "getArtist", "id", "" },
        [MUSICSRV_NEWEST]    = { "getAlbumList2", NULL, "&type=newest&size=100" },
        [MUSICSRV_SEARCH]    = { "search3", "query", "&artistCount=40&albumCount=100&songCount=0" },
        [MUSICSRV_SONGS_OF]  = { "getAlbum", "id", "" },
    };
    return subsonic_url(url, MS_URL_MAX, l->base, l->user, l->token, l->salt, ask[what].method, ask[what].name, about,
                        ask[what].more);
}

/* Whether the tag it is at is a row, and of what kind. */
static bool is_row(const subsonic_doc_t *d, int *kind)
{
    const bool found = subsonic_is(d->parent, "searchResult3");
    if (subsonic_is(d->name, "artist") && (found || subsonic_is(d->parent, "index")))
        *kind = MUSICSRV_ARTIST;
    else if (subsonic_is(d->name, "album") && (found || subsonic_is(d->parent, "artist") || subsonic_is(d->parent, "albumList2")))
        *kind = MUSICSRV_ALBUM;
    else if (subsonic_is(d->name, "song") && subsonic_is(d->parent, "album"))
        *kind = MUSICSRV_SONG;
    else
        return false;
    return true;
}

/* The rows of an answer, in PSRAM: counted, then read. */
static musicsrv_state_t read_rows(const char *body, size_t got, musicsrv_row_t **rows, int *count, char album[SONGPATH_ALBUM_MAX])
{
    static subsonic_doc_t d;
    int kind, n = 0;
    switch (subsonic_open(&d, body, got)) {
    case SUBSONIC_OK:      break;
    case SUBSONIC_REFUSED: return MUSICSRV_REFUSED;
    case SUBSONIC_GONE:    return MUSICSRV_GONE;
    case SUBSONIC_NOT_ONE: return MUSICSRV_NOT_ONE;
    default:               return MUSICSRV_NO_ANSWER;
    }
    int first_disc = -1;
    bool discs = false;
    while (n < MUSICSRV_ROWS_MAX && subsonic_next(&d)) {
        if (!is_row(&d, &kind)) continue;
        n++;
        if (kind != MUSICSRV_SONG) continue;
        const int disc = subsonic_number(&d, "discNumber");
        if (first_disc < 0) first_disc = disc;
        discs = discs || disc != first_disc;
    }
    *count = 0;
    if (!n) return MUSICSRV_HERE;
    musicsrv_row_t *r = heap_caps_calloc((size_t)n, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) return MUSICSRV_FAILED;

    static char title[256], of[256], suffix[16], probe[SONGPATH_EXT_MAX + 2];
    int i = 0;
    (void)subsonic_open(&d, body, got);
    while (i < n && subsonic_next(&d)) {
        if (subsonic_is(d.name, "album") && subsonic_is(d.parent, "subsonic-response")) {
            (void)subsonic_attr(&d, "artist", of, sizeof(of));
            (void)subsonic_attr(&d, "name", title, sizeof(title));
            songpath_album(of, title, album);
        }
        if (!is_row(&d, &kind)) continue;
        musicsrv_row_t *w = &r[i++];
        w->kind = kind;
        (void)subsonic_attr(&d, "id", w->id, sizeof(w->id));
        if (kind != MUSICSRV_SONG) {
            (void)subsonic_attr(&d, "name", w->name, sizeof(w->name));
            if (kind == MUSICSRV_ALBUM) w->number = subsonic_number(&d, "year");
            continue;
        }
        (void)subsonic_attr(&d, "title", title, sizeof(title));
        (void)subsonic_attr(&d, "title", w->name, sizeof(w->name));
        w->number = subsonic_number(&d, "duration");
        (void)subsonic_attr(&d, "suffix", suffix, sizeof(suffix));
        songpath_ext(suffix, w->ext);
        snprintf(probe, sizeof(probe), "a.%s", w->ext);
        if (!w->ext[0] || !decoder_supports(probe)) w->ext[0] = '\0';
        songpath_file(subsonic_number(&d, "discNumber"), subsonic_number(&d, "track"), title, discs, w->file);
        /* Two of one name on an album: the second is " (2)". */
        const size_t len = strlen(w->file);
        int same = 1;
        for (int k = 0; k < i - 1; k++)
            if (!strncasecmp(r[k].file, w->file, len) && (!r[k].file[len] || !strncmp(r[k].file + len, " (", 2))) same++;
        songpath_again(w->file, same);
    }
    *rows = r;
    *count = i;
    return MUSICSRV_HERE;
}

static void task(void *arg)
{
    (void)arg;
    static login_t l;
    static char about[MUSICSRV_ID_MAX], url[MS_URL_MAX], album[SONGPATH_ALBUM_MAX];
    lock();
    while (s_wanted) {
        const musicsrv_what_t what = s_what;
        l = what == MUSICSRV_HELLO ? s_try : s_login;
        memcpy(about, s_about, sizeof(about));
        s_wanted = false;
        unlock();

        musicsrv_state_t st = MUSICSRV_NO_ANSWER;
        musicsrv_row_t *rows = NULL;
        int n = 0;
        album[0] = '\0';
        if (l.base[0] && url_for(&l, what, about, url)) {
            char *body = NULL;
            size_t got = 0;
            const int status = get(url, &body, &got);
            if (status == 200) st = body ? read_rows(body, got, &rows, &n, album) : MUSICSRV_FAILED;
            else if (status == 401 || status == 403) st = MUSICSRV_REFUSED;
            else if (status == 404) st = MUSICSRV_NOT_ONE;
            free(body);
            ESP_LOGI(TAG, "%.*s: HTTP %d, %u bytes, %d rows, state %d", subsonic_shown(url), url, status, (unsigned)got, n, (int)st);
        }
        memset(url, 0, sizeof(url));
        if (what == MUSICSRV_HELLO && st == MUSICSRV_HERE && !save(&l)) st = MUSICSRV_FAILED;

        lock();
        if (what == MUSICSRV_HELLO && st == MUSICSRV_HERE) s_login = l;
        if (!s_wanted) {                /* else nobody waits for this one */
            musicsrv_row_t *old = s_rows;
            s_rows = rows;
            rows = old;
            s_n = n;
            s_state = st;
            memcpy(s_album, album, sizeof(s_album));
            s_gen++;
        }
        unlock();
        free(rows);
        lock();
    }
    s_busy = false;
    unlock();
    ESP_LOGI(TAG, "stack: %u bytes never used of %u", (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)MS_STACK);
    vTaskDelete(NULL);
}

/* With the mutex held, which it lets go of. */
static void want(musicsrv_what_t what, const char *about)
{
    s_what = what;
    snprintf(s_about, sizeof(s_about), "%s", about ? about : "");
    s_wanted = true;
    s_n = 0;
    s_state = MUSICSRV_ASKING;
    s_gen++;
    const bool start = !s_busy;
    s_busy = true;
    unlock();
    if (!start || xTaskCreate(task, "musicsrv", MS_STACK, NULL, 3, NULL) == pdPASS) return;
    ESP_LOGE(TAG, "no task");
    lock();
    s_busy = s_wanted = false;
    s_state = MUSICSRV_FAILED;
    s_gen++;
    unlock();
}

void musicsrv_ask(musicsrv_what_t what, const char *about)
{
    if (what == MUSICSRV_HELLO) return;
    lock();
    want(what, about);
}

bool musicsrv_login(const char *address, const char *user, const char *password)
{
    char base[SUBSONIC_BASE_MAX], salt[17];
    if (!user[0] || !password[0] || strlen(user) >= MS_USER_MAX || !subsonic_base(address, base, sizeof(base))) return false;
    for (int i = 0; i < 16; i += 8) snprintf(salt + i, 9, "%08" PRIx32, (uint32_t)esp_random());
    lock();
    memset(&s_try, 0, sizeof(s_try));
    snprintf(s_try.base, sizeof(s_try.base), "%s", base);
    snprintf(s_try.user, sizeof(s_try.user), "%s", user);
    snprintf(s_try.salt, sizeof(s_try.salt), "%s", salt);
    subsonic_md5(password, salt, s_try.token);
    want(MUSICSRV_HELLO, NULL);
    return true;
}

musicsrv_state_t musicsrv_state(int *n, char album[SONGPATH_ALBUM_MAX], uint32_t *gen)
{
    lock();
    const musicsrv_state_t st = s_state;
    if (n) *n = s_n;
    if (album) memcpy(album, s_album, sizeof(s_album));
    if (gen) *gen = s_gen;
    unlock();
    return st;
}

bool musicsrv_row(int i, musicsrv_row_t *out)
{
    lock();
    const bool ok = i >= 0 && i < s_n && s_rows;
    if (ok) *out = s_rows[i];
    unlock();
    return ok;
}

bool musicsrv_song_url(const char *id, char *out, size_t cap)
{
    lock();
    const bool ok = s_login.base[0] && subsonic_url(out, cap, s_login.base, s_login.user, s_login.token, s_login.salt,
                                                    "download", "id", id, "");
    unlock();
    return ok;
}
