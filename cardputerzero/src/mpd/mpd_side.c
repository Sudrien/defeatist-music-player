/* SPDX-License-Identifier: MIT */
#include "mpd_side.h"
/* The player's own, as named here. */
#undef mpdq_path
#undef playlist_current
#undef accept

#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include "approve.h"
#include "browser.h"
#include "cuedir.h"
#include "decoder.h"
#include "../../../m5tab5/main/hotspot.h"       /* src/platform has one too */
#include "m3uline.h"
#include "medialib.h"
#include "mpd.h"
#include "mpdqueue.h"
#include "../../../m5tab5/main/settings.h"      /* this app has one too */
#include "stationlist.h"
#include "../../../m5tab5/main/stations.h"
#include "ui.h"
#include "uireq.h"
#include "wifi.h"

bool mpdside_peer_ok(int fd);               /* player.cpp: lan.h's */
void mpdside_wait(void) { const struct timespec t = {0, 2000000}; nanosleep(&t, NULL); }

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;    /* what both threads have */
static char s_ip[64];
static int s_port = 6600;
static approve_list_t s_list;
static approve_pending_t s_pend;

/* The screen's thread's. */
static char s_addresses[4096];
static bool s_up, s_again, s_then;          /* s_then: the drive is to be gone through next */
static bool s_rg;
static int s_xfade;          /* seconds; Settings' Crossfade */
static int s_order = PLAY_ORDER_ALL, s_queue_at = -1;
static station_t s_station;                 /* what plays */

#define WITH_LOCK(x) do { pthread_mutex_lock(&s_mu); x; pthread_mutex_unlock(&s_mu); } while (0)

/* ---- what mpd.c and medialib.c ask of the player ------------------------- */

const char *mpdside_queue_path(int i)
{
    static _Thread_local char v[512];
    const char *p = mpdq_path(i);
    return p && vfs_from_real(p, v, sizeof v) ? v : p;
}
int mpdside_queue_at(void) { return s_queue_at; }
int mpdside_port(void) { int p; WITH_LOCK(p = s_port); return p; }

int mpdside_accept(int s, struct sockaddr *a, socklen_t *n)
{
    const int fd = accept(s, a, n);
    if (fd < 0 || mpdside_peer_ok(fd)) return fd;
    ESP_LOGW("mpd", "refused a connection from outside this network");
    close(fd);
    return -1;
}

bool wifi_sta_ip(char *ip, size_t n)
{
    WITH_LOCK(snprintf(ip, n, "%s", s_ip));
    return ip[0] != '\0';
}
bool hotspot_ip(char *out, size_t n) { (void)out; (void)n; return false; }
bool wifi_ntp_synced(void) { return time(NULL) > 1700000000; }      /* the board has been told, if it is not the past */
int64_t settings_now(void) { return (int64_t)time(NULL); }
bool settings_rg_enabled(void) { return s_rg; }
uint8_t settings_crossfade_sec(void) { return (uint8_t)s_xfade; }
play_order_t browser_order(void) { return (play_order_t)s_order; }
const char *ui_action_name(ui_action_kind_t k)
{
    static _Thread_local char b[16];
    snprintf(b, sizeof b, "press %d", (int)k);
    return b;
}

/* Two lists: the one that plays, for mpd_publish(), which is the screen's
 * thread's; and the file's, for the server's `listplaylist` of it. */
int player_stations_read(void);             /* player.cpp: stations.h's, of the server's thread */
bool player_station_get(int i, station_t *out);
bool player_station_keep(const char *name, const char *url);
#define PLAYING (-1)
int stations_index(void) { return PLAYING; }
bool stations_get(int i, station_t *out)
{
    if (i != PLAYING) return player_station_get(i, out);
    *out = s_station;
    return true;
}
int stations_count(void) { return player_stations_read(); }
storage_id_t stations_volume(void) { return STORAGE_SD; }
const char *stations_source(void) { return STATIONS_FILENAME; }
bool stations_append(const char *name, const char *url) { return player_station_keep(name, url); }

/* ---- which addresses (approve.h) ------------------------------------------- */

static void key_of(const uint8_t addr[APPROVE_ADDR], uint8_t key[APPROVE_KEY])
{
    memset(key, 0, APPROVE_KEY);
    memcpy(key, addr, APPROVE_ADDR);
}

bool approve_mpd_ok(const uint8_t addr[APPROVE_ADDR])
{
    uint8_t key[APPROVE_KEY];
    key_of(addr, key);
    bool ok;
    WITH_LOCK(ok = approve_list_find(&s_list, key) >= 0);
    return ok;
}
approve_ask_t approve_mpd_ask(const uint8_t addr[APPROVE_ADDR])
{
    approve_ask_t a;
    WITH_LOCK(a = approve_pend_ask(&s_pend, APPROVE_FOR_MPD, addr, addr, esp_timer_get_time()));
    return a;
}
approve_state_t approve_mpd_collect(const uint8_t addr[APPROVE_ADDR])
{
    approve_state_t s;
    WITH_LOCK(s = approve_pend_collect(&s_pend, APPROVE_FOR_MPD, addr, esp_timer_get_time(), NULL));
    return s;
}

static void addresses_load(void)
{
    FILE *f = fopen(s_addresses, "r");
    char line[64];
    while (f && fgets(line, sizeof line, f)) {
        uint8_t a[APPROVE_ADDR] = {0}, key[APPROVE_KEY];
        line[strcspn(line, "\n")] = '\0';
        a[10] = a[11] = 0xff;
        if (inet_pton(AF_INET, line, a + 12) != 1) continue;
        key_of(a, key);
        approve_list_add(&s_list, key);
    }
    if (f) fclose(f);
}

/* A line each, the latest last, beside it and moved over. */
static void addresses_save(void)
{
    approve_list_t l;
    WITH_LOCK(l = s_list);
    char tmp[sizeof s_addresses + 8];
    snprintf(tmp, sizeof tmp, "%s.new", s_addresses);
    FILE *f = fopen(tmp, "w");
    bool ok = f != NULL;
    for (uint32_t after = 0; ok;) {
        const approve_slot_t *next = NULL;
        for (int i = 0; i < APPROVE_MAX; i++) {
            if (l.s[i].seq > after && (!next || l.s[i].seq < next->seq)) next = &l.s[i];
        }
        if (!next) break;
        after = next->seq;
        char b[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, next->key + 12, b, sizeof b);
        ok = fprintf(f, "%s\n", b) > 0;
    }
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f) ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, s_addresses) != 0) ESP_LOGW("mpd", "%s cannot be written", s_addresses);
}

bool mpdside_asking(char *who, size_t size)
{
    bool is;
    WITH_LOCK(
        approve_pend_tick(&s_pend, esp_timer_get_time());
        is = s_pend.state == APPROVE_WAITING;
        if (is) inet_ntop(AF_INET, s_pend.addr + 12, who, (socklen_t)size);
    );
    return is;
}

void mpdside_answer(bool yes)
{
    uint8_t key[APPROVE_KEY];
    bool add;
    WITH_LOCK(
        key_of(s_pend.addr, key);
        add = approve_pend_answer(&s_pend, yes, NULL, esp_timer_get_time()) && yes;
        if (add) approve_list_add(&s_list, key);
    );
    if (add) addresses_save();
}

int mpdside_allowed(void)
{
    int n;
    WITH_LOCK(n = approve_list_count(&s_list));
    return n;
}

void mpdside_forget(void)
{
    WITH_LOCK(approve_list_clear(&s_list); memset(&s_pend, 0, sizeof s_pend));
    addresses_save();
    s_again = true;             /* the server's clients with it */
}

/* ---- ui_task ------------------------------------------------------------------ */

void mpdside_init(const char *addresses)
{
    snprintf(s_addresses, sizeof s_addresses, "%s", addresses);
    addresses_load();
    uireq_init();
    mpd_init();
}

bool mpdside_poll(bool on, int port, const char *ip)
{
    bool moved;
    WITH_LOCK(moved = port != s_port; s_port = port; snprintf(s_ip, sizeof s_ip, "%s", ip));
    if (moved || !on) s_again = s_up || s_again;
    mpd_poll(on && !s_again);
    s_up = mpd_running();
    if (!s_up) s_again = false;
    if (on) medialib_poll();
    if (on && s_then && !medialib_busy()) s_then = !medialib_request(STORAGE_USB) && storage_present(STORAGE_USB);
    return s_up;
}

void mpdside_end(void)
{
    mpd_poll(false);
    for (int i = 0; i < 2000 && mpd_running(); i++) mpdside_wait();
}

bool mpdside_running(void) { return mpd_running(); }
int mpdside_clients(void) { return mpd_clients(); }
void mpdside_media_changed(void) { mpd_media_changed(); }

bool mpdside_take(mpdside_ask_t *a)
{
    char path[512];
    bool folder = false;
    memset(a, 0, offsetof(mpdside_ask_t, path));
    a->path[0] = a->name[0] = '\0';

    if (uireq_take_open(path, sizeof path, &folder)) {
        a->kind = MPDSIDE_OPEN;
        /* Cantata's "#StreamName=Name" (5202). */
        char *hash = strrchr(path, '#');
        if (hash && strncmp(hash + 1, "StreamName=", 11) == 0) {
            snprintf(a->name, sizeof a->name, "%s", hash + 12);
            *hash = '\0';
        }
        snprintf(a->path, sizeof a->path, "%s", path);
        return true;
    }
    uireq_edit_t e;
    if (uireq_take_edit(&e, path, sizeof path)) {
        static const mpdside_kind_t kinds[] = {
            [UIREQ_EDIT_ADD] = MPDSIDE_ADD, [UIREQ_EDIT_ADD_NEXT] = MPDSIDE_NONE, [UIREQ_EDIT_DELETE] = MPDSIDE_DELETE,
            [UIREQ_EDIT_MOVE] = MPDSIDE_MOVE, [UIREQ_EDIT_CLEAR] = MPDSIDE_CLEAR, [UIREQ_EDIT_SHUFFLE] = MPDSIDE_SHUFFLE,
            [UIREQ_EDIT_LOAD] = MPDSIDE_LOAD,
        };
        a->kind = kinds[e.kind];
        a->seq = e.seq;
        a->id = e.id;
        a->value = e.pos;
        if (e.kind == UIREQ_EDIT_LOAD) snprintf(a->path, sizeof a->path, "%s", path);
        else if (!vfs_to_real(path, a->path, sizeof a->path)) a->path[0] = '\0';
        return true;
    }
    ui_action_t p;
    if (!uireq_take_press(&p)) return false;
    a->value = p.value;
    switch (p.kind) {
    case UI_ACTION_PLAY_PAUSE: a->kind = MPDSIDE_TOGGLE; break;
    case UI_ACTION_PLAY:       a->kind = MPDSIDE_PLAY; break;
    case UI_ACTION_PAUSE:      a->kind = MPDSIDE_PAUSE; break;
    case UI_ACTION_NEXT:       a->kind = MPDSIDE_NEXT; break;
    case UI_ACTION_PREV:       a->kind = MPDSIDE_PREV; break;
    case UI_ACTION_SEEK:       /* only ever 0 % */
    case UI_ACTION_SEEK_SEC:   a->kind = MPDSIDE_SEEK; break;
    case UI_ACTION_VOLUME:     a->kind = MPDSIDE_VOLUME; break;
    case UI_ACTION_REPLAYGAIN: a->kind = MPDSIDE_REPLAYGAIN; break;
    case UI_ACTION_CROSSFADE:  a->kind = MPDSIDE_CROSSFADE; break;
    case UI_ACTION_ORDER:      a->kind = MPDSIDE_ORDER; break;
    case UI_ACTION_PLAY_ID:
        a->kind = MPDSIDE_PLAY_ID;
        a->id = (uint32_t)p.value;
        a->value = p.at_sec > 0 ? p.at_sec : 0;
        break;
    default: break;             /* taken, and nothing */
    }
    return true;
}

void mpdside_done(uint32_t seq, mpdside_how_t how, uint32_t id)
{
    static const uireq_done_t hows[] = {
        [MPDSIDE_OK] = UIREQ_DONE_OK, [MPDSIDE_NO_FILE] = UIREQ_DONE_NO_FILE, [MPDSIDE_NOT_TRACK] = UIREQ_DONE_NOT_TRACK,
        [MPDSIDE_FULL] = UIREQ_DONE_FULL, [MPDSIDE_BAD_POS] = UIREQ_DONE_BAD_POS, [MPDSIDE_GONE] = UIREQ_DONE_GONE,
    };
    uireq_edit_done(seq, hows[how], id);
}

/* player.c's queue_load_m3u(). */
bool mpdside_playlist(const char *path, bool (*add)(void *ctx, const char *track), void *ctx)
{
    static char line[4096];
    FILE *f = vfs_fopen(path, "r");
    if (!f) return false;
    m3u_enc_t enc = m3u_enc_of_name(path);
    bool go = true;
    while (go && fgets(line, sizeof line, f)) {
        if (m3u_directive(line, &enc)) continue;
        if (m3u_line_clean(line, sizeof line, enc) <= 0 || line[0] == '#' || strstr(line, "://")) continue;
        const bool named = !strncmp(line, "sd/", 3) || !strncmp(line, "usb/", 4);
        const char *const at[] = {STORAGE_SD_MOUNT "/", STORAGE_USB_MOUNT "/"};
        for (int i = 0; i < 2; i++) {
            char v[sizeof line + 8], real[sizeof line + 8], audio[1024];
            if (line[0] == '/') snprintf(v, sizeof v, "%s", line);
            else snprintf(v, sizeof v, "%s%s", named ? "/" : at[i], line);
            struct stat st;
            if (vfs_to_real(v, real, sizeof real) && decoder_supports(real) &&
                stat(cuedir_file_of(real, audio, sizeof audio), &st) == 0 && S_ISREG(st.st_mode)) {
                go = add(ctx, real);
                break;
            }
            if (named || line[0] == '/') break;
        }
    }
    fclose(f);
    return true;
}

void mpdside_publish(const mpdside_state_t *s)
{
    static char shown[4096];
    s_rg = s->replaygain;
    s_xfade = s->crossfade;
    s_order = s->order;
    s_queue_at = s->queue_at;
    if (s->station) {
        snprintf(s_station.url, sizeof s_station.url, "%.511s", s->path);
        shown[0] = '\0';
    } else if (!vfs_from_real(s->path, shown, sizeof shown)) {
        snprintf(shown, sizeof shown, "%s", s->path);
    }
    static ui_state_t st;
    memset(&st, 0, sizeof st);
    st.title = s->title;
    st.artist = s->artist;
    st.album = s->album;
    st.playing = s->playing;
    st.can_seek = s->can_seek;
    st.stats_valid = s->known;
    st.pos_sec = s->pos_sec;
    st.len_sec = s->len_sec;
    st.volume = s->volume;
    mpd_publish(&st, shown, s->station);
}

mpdside_library_t mpdside_library(void)
{
    mpdside_library_t l = {0, medialib_busy(), false};
    for (int v = 0; v < STORAGE_COUNT; v++) {
        medialib_status_t s;
        medialib_status((storage_id_t)v, &s);
        if (!storage_present((storage_id_t)v)) continue;
        l.tracks += s.stats.keep + s.stats.add + s.stats.update + s.stats.revive;
        l.failed = l.failed || s.state == MEDIALIB_FAILED;
        l.busy = l.busy || s.pending;
    }
    return l;
}

/* All of it; the second after the first, as it comes from `update`. */
void mpdside_reindex(void)
{
    medialib_request(STORAGE_SD);
    s_then = true;
}
