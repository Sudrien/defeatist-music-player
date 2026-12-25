/*
 * replaygain.c -- see replaygain.h for the format and why it is JSONL.
 *
 * SPDX-License-Identifier: MIT
 */
#include "replaygain.h"

#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "cuedir.h"
#include "cuesheet.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "storage.h"
#include "storage_io.h"

/* 9028: cardputerzero/ has its own, for how Linux reads FAT's dates. */
#ifndef REPLAYGAIN_STAT
#define REPLAYGAIN_STAT stat
#endif

/* 10023: and its own way to be sure that a file is on the disk, before it is
 * closed. FatFs writes all it has as it closes one. */
#ifndef REPLAYGAIN_ON_DISK
#define REPLAYGAIN_ON_DISK(f, path) true
#endif

/* After the sidecar's name: see append_record(). */
#define BACKUP ".bak"

/*
 * 9028: WHETHER TWO DATES ARE ONE FILE'S, READ BY TWO DEVICES.
 *
 * A drive goes between this player and a CardputerZero (or a PC), and the
 * record has to be believed on both. FAT and exFAT keep a local clock;
 * this player takes it for UTC, others add a zone, or exFAT's own field
 * for one, which FatFs does not read. So a whole number of quarter hours,
 * up to the 14 h zones go, is the same date. And a second either way:
 * exFAT has an odd second in a field of its own that FatFs leaves out.
 *
 * What it costs: a file replaced by one of exactly the same size, at
 * exactly such a distance, is not measured again.
 */
static bool same_date(int64_t a, int64_t b)
{
    const int64_t d = a > b ? a - b : b - a;
    const int64_t r = d % 900;
    return d <= 14 * 3600 + 1 && (r <= 1 || r == 899);
}

/*
 * stat() for a track path. A cue track ("X.cue#03") is not a file, so
 * the size and date that key the sidecar are the audio file's behind
 * it. The buffer is heap, not stack: these run on whatever task asked.
 */
static int rg_stat(const char *path, struct stat *st)
{
    if (!cue_vpath_split(path, NULL)) return REPLAYGAIN_STAT(path, st);
    char *buf = malloc(600);
    if (!buf) return -1;
    const char *real = cuedir_file_of(path, buf, 600);
    const int r = real ? REPLAYGAIN_STAT(real, st) : -1;
    free(buf);
    return r;
}

static const char *TAG = "tab5_rg";

/* A line with a full 720-column waveform is about a kilobyte of base64
 * plus the rest of the object. Two of them plus slack. */
#define RG_LINE_MAX     (2048)

/* ------------------------------------------------------------------ */
/* base64, because raw envelope bytes are not JSON-safe.               */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode(const uint8_t *in, size_t n, char *out, size_t out_len)
{
    const size_t need = ((n + 2) / 3) * 4 + 1;
    if (out_len < need) return 0;

    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t a = in[i];
        const uint32_t b = (i + 1 < n) ? in[i + 1] : 0;
        const uint32_t c = (i + 2 < n) ? in[i + 2] : 0;
        const uint32_t v = (a << 16) | (b << 8) | c;

        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < n) ? B64[(v >> 6) & 0x3F] : '=';
        out[o++] = (i + 2 < n) ? B64[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t b64_decode(const char *in, uint8_t *out, size_t out_len)
{
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;

    for (const char *p = in; *p; p++) {
        if (*p == '=' || *p == '\r' || *p == '\n') break;
        const int v = b64_val(*p);
        if (v < 0) continue;               /* skip anything unexpected */
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o < out_len) out[o++] = (uint8_t)((acc >> bits) & 0xFF);
            else return o;
        }
    }
    return o;
}

/* ------------------------------------------------------------------ */

/*
 * "." + filename + ".rgcache", next to the track. A dotfile, so
 * storage_is_hidden() keeps it out of the chooser and the playlist scan
 * for the same reason it keeps out macOS's "._Name.mp3" forks.
 *
 * The arithmetic is written out rather than snprintf'd for the reason
 * storage_join_path() gives: a truncated path is a path to a different
 * file, and opening that silently is worse than refusing.
 */
static bool sidecar_path(const char *track_path, char *out, size_t out_len)
{
    const char *slash = strrchr(track_path, '/');
    const char *name = slash ? slash + 1 : track_path;
    const size_t dir_len = (size_t)(name - track_path);
    static const char suffix[] = ".rgcache";

    const size_t need = dir_len + 1 + strlen(name) + strlen(suffix) + 1;
    if (need > out_len) return false;

    memcpy(out, track_path, dir_len);
    out[dir_len] = '.';
    strcpy(out + dir_len + 1, name);
    strcat(out, suffix);
    return true;
}

/* Parse one JSON object into *out. False when the line is not usable,
 * which includes a torn line and a line about a different revision of
 * the track. */
/* False if there is nothing in it. `its`: it is a record of this file, and so the
 * current one, with something in it or not (10024). */
static bool parse_line(const char *line, uint32_t filesize, int64_t mtime,
                       replaygain_t *out, bool *its)
{
    cJSON *root = cJSON_Parse(line);
    if (!root) return false;

    bool ok = false;

    const cJSON *fv = cJSON_GetObjectItemCaseSensitive(root, "format_version");
    const cJSON *fs = cJSON_GetObjectItemCaseSensitive(root, "filesize");
    const cJSON *mt = cJSON_GetObjectItemCaseSensitive(root, "mtime");

    if (!cJSON_IsNumber(fv) || fv->valueint != REPLAYGAIN_FORMAT_VERSION) goto done;
    if (!cJSON_IsNumber(fs) || !cJSON_IsNumber(mt)) goto done;

    /* Staleness. Checked per line rather than once for the file,
     * because every line carries the key and the last good line is the
     * one being trusted. */
    if ((uint32_t)fs->valuedouble != filesize) goto done;
    if (!same_date((int64_t)mt->valuedouble, mtime)) goto done;   /* 9028 */
    *its = true;

    memset(out, 0, sizeof(*out));
    out->filesize = filesize;
    out->mtime = mtime;

    const cJSON *wf = cJSON_GetObjectItemCaseSensitive(root, "waveform");
    if (cJSON_IsObject(wf)) {
        const cJSON *lv = cJSON_GetObjectItemCaseSensitive(wf, "level");
        const cJSON *cols = cJSON_GetObjectItemCaseSensitive(wf, "columns");
        const cJSON *sc = cJSON_GetObjectItemCaseSensitive(wf, "sec");

        if (cJSON_IsString(lv) && cJSON_IsNumber(cols)) {
            int n = cols->valueint;
            if (n > REPLAYGAIN_COLUMNS) n = REPLAYGAIN_COLUMNS;
            if (n > 0) {
                const size_t got = b64_decode(lv->valuestring,
                                              out->waveform.level,
                                              sizeof(out->waveform.level));
                /* A short decode means a truncated or damaged line.
                 * Take what decoded rather than the declared width, or
                 * the tail of the envelope is whatever was in the
                 * struct. */
                if (got < (size_t)n) n = (int)got;
            }
            /*
             * One column is not an envelope. 0804 stopped writing them;
             * this stops the ones already on cards from being drawn.
             * The player renders whatever width the record declares, so
             * a single column became a full-height block across a whole
             * track -- which is not a damaged waveform, it is a
             * measurement of a decode that failed after one block.
             */
            if (n == 1) {
                n = 0;
            }
            if (n > 0) {
                out->waveform.present = true;
                out->waveform.columns = n;
                out->waveform.sec = cJSON_IsNumber(sc)
                                    ? (uint32_t)sc->valuedouble : 0;
            }
        }
    }

    const cJSON *ld = cJSON_GetObjectItemCaseSensitive(root, "loudness");
    if (cJSON_IsObject(ld)) {
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(ld, "version");
        const cJSON *lu = cJSON_GetObjectItemCaseSensitive(ld, "integrated_lufs");
        const cJSON *pk = cJSON_GetObjectItemCaseSensitive(ld, "sample_peak_dbfs");
        const cJSON *bl = cJSON_GetObjectItemCaseSensitive(ld, "blocks");

        /* A different LOUDNESS_VERSION is not corruption -- it is a
         * number measured by different rules. Dropped so the next full
         * play recomputes it, while the waveform above survives. */
        /* And blocks: a loudness the gate never opened for is not a
         * quiet track, it is arithmetic over nothing. -46 LUFS asks for
         * about +32 dB of gain, which is what makes this worth refusing
         * on the way in as well as on the way out. */
        const bool gated_something = !cJSON_IsNumber(bl) || bl->valueint > 0;

        if (cJSON_IsNumber(ver) && ver->valueint == LOUDNESS_VERSION &&
            cJSON_IsNumber(lu) && gated_something) {
            out->loudness.present = true;
            out->loudness.integrated_lufs = (float)lu->valuedouble;
            out->loudness.sample_peak_dbfs = cJSON_IsNumber(pk)
                                             ? (float)pk->valuedouble : 0.0f;
            out->loudness.blocks = cJSON_IsNumber(bl)
                                   ? (uint32_t)bl->valuedouble : 0;
        }
    }

    const cJSON *ar = cJSON_GetObjectItemCaseSensitive(root, "art");
    if (cJSON_IsObject(ar)) {
        const cJSON *ha = cJSON_GetObjectItemCaseSensitive(ar, "has_art");
        const cJSON *of = cJSON_GetObjectItemCaseSensitive(ar, "offset");
        const cJSON *ln = cJSON_GetObjectItemCaseSensitive(ar, "length");
        /* 8056: "has_art" is whether anyone looked in the file; an art
         * section with only an "ext" -- the downloader's, which did not
         * look -- leaves that unknown. */
        out->art.present = cJSON_IsBool(ha);
        out->art.has_art = cJSON_IsTrue(ha);
        out->art.offset = cJSON_IsNumber(of) ? (uint32_t)of->valuedouble : 0;
        out->art.length = cJSON_IsNumber(ln) ? (uint32_t)ln->valuedouble : 0;
        /* A claimed cover with no length is not a location, it is a
         * broken record. Demoted to a definite absence rather than
         * believed, so the next look re-reads the tag. */
        if (out->art.has_art && out->art.length == 0) out->art.present = false;
        /* 8055: a picture beside the file, by name -- one name, in the
         * track's folder; anything with a '/' in it is not believed. */
        const cJSON *ex = cJSON_GetObjectItemCaseSensitive(ar, "ext");
        if (!out->art.has_art && cJSON_IsString(ex) && ex->valuestring[0] &&
            !strchr(ex->valuestring, '/') && strcmp(ex->valuestring, "..") &&
            strlen(ex->valuestring) < sizeof(out->art.ext))
            snprintf(out->art.ext, sizeof(out->art.ext), "%s", ex->valuestring);
    }

    const cJSON *fm = cJSON_GetObjectItemCaseSensitive(root, "format");
    if (cJSON_IsObject(fm)) {
        const cJSON *sc = cJSON_GetObjectItemCaseSensitive(fm, "sec");
        const cJSON *sr = cJSON_GetObjectItemCaseSensitive(fm, "sample_rate");
        const cJSON *ch = cJSON_GetObjectItemCaseSensitive(fm, "channels");
        const cJSON *kb = cJSON_GetObjectItemCaseSensitive(fm, "kbps");
        const cJSON *cd = cJSON_GetObjectItemCaseSensitive(fm, "codec");
        const cJSON *gd = cJSON_GetObjectItemCaseSensitive(fm, "enc_delay");
        const cJSON *gp = cJSON_GetObjectItemCaseSensitive(fm, "enc_padding");
        out->format.present = true;
        out->format.sec = cJSON_IsNumber(sc) ? (uint32_t)sc->valuedouble : 0;
        out->format.sample_rate = cJSON_IsNumber(sr) ? (uint32_t)sr->valuedouble : 0;
        out->format.channels = cJSON_IsNumber(ch) ? (uint8_t)ch->valuedouble : 0;
        out->format.kbps = cJSON_IsNumber(kb) ? (uint16_t)kb->valuedouble : 0;
        if (cJSON_IsString(cd)) {
            snprintf(out->format.codec, sizeof(out->format.codec), "%s",
                     cd->valuestring);
        }
        /* Both or neither: a delay without a padding is half a trim and
         * would clip the end of every gapless track that used it. */
        out->format.has_gapless = cJSON_IsNumber(gd) && cJSON_IsNumber(gp);
        if (out->format.has_gapless) {
            out->format.enc_delay = (uint16_t)gd->valuedouble;
            out->format.enc_padding = (uint16_t)gp->valuedouble;
        }
    }

    const cJSON *tg = cJSON_GetObjectItemCaseSensitive(root, "tags");
    if (cJSON_IsObject(tg)) {
        const cJSON *ti = cJSON_GetObjectItemCaseSensitive(tg, "title");
        const cJSON *ac = cJSON_GetObjectItemCaseSensitive(tg, "artist");
        const cJSON *al = cJSON_GetObjectItemCaseSensitive(tg, "album");
        out->tags.present = true;
        if (cJSON_IsString(ti)) snprintf(out->tags.title, sizeof(out->tags.title), "%s", ti->valuestring);
        if (cJSON_IsString(ac)) snprintf(out->tags.artist, sizeof(out->tags.artist), "%s", ac->valuestring);
        if (cJSON_IsString(al)) snprintf(out->tags.album, sizeof(out->tags.album), "%s", al->valuestring);
    }

    const cJSON *ix = cJSON_GetObjectItemCaseSensitive(root, "index");
    if (cJSON_IsObject(ix)) {
        const cJSON *sp = cJSON_GetObjectItemCaseSensitive(ix, "spacing_sec");
        const cJSON *of = cJSON_GetObjectItemCaseSensitive(ix, "offset");
        const cJSON *sa = cJSON_GetObjectItemCaseSensitive(ix, "sample");
        if (cJSON_IsArray(of) && cJSON_IsArray(sa) && cJSON_IsNumber(sp)) {
            const int no = cJSON_GetArraySize(of);
            const int ns = cJSON_GetArraySize(sa);
            /* Ragged arrays mean a truncated or edited line. Taking the
             * shorter would pair an offset with the wrong sample, which
             * seeks to the wrong place silently -- worse than no index. */
            if (no == ns && no > 0 && no <= REPLAYGAIN_INDEX_MAX) {
                bool good = true;
                for (int k = 0; k < no; k++) {
                    const cJSON *a = cJSON_GetArrayItem(of, k);
                    const cJSON *b = cJSON_GetArrayItem(sa, k);
                    if (!cJSON_IsNumber(a) || !cJSON_IsNumber(b)) { good = false; break; }
                    out->index.offset[k] = (uint32_t)a->valuedouble;
                    out->index.sample[k] = (uint32_t)b->valuedouble;
                }
                /* Offsets past the end of the file are a record about a
                 * different file that happened to match size and mtime,
                 * or a corrupted one. Either way, not seekable. */
                for (int k = 0; good && k < no; k++) {
                    if (out->index.offset[k] >= filesize) good = false;
                }
                if (good) {
                    out->index.present = true;
                    out->index.count = no;
                    out->index.spacing_sec = (uint32_t)sp->valuedouble;
                }
            }
        }
    }

    const cJSON *at = cJSON_GetObjectItemCaseSensitive(root, "attempts");
    if (cJSON_IsObject(at)) {
        const cJSON *ab = cJSON_GetObjectItemCaseSensitive(at, "abandoned");
        if (cJSON_IsNumber(ab)) {
            out->attempts.present = true;
            out->attempts.abandoned = (uint32_t)ab->valuedouble;
        }
    }

    const cJSON *fd = cJSON_GetObjectItemCaseSensitive(root, "fade");
    if (cJSON_IsObject(fd)) {
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(fd, "version");
        const cJSON *hf  = cJSON_GetObjectItemCaseSensitive(fd, "has_fade");
        const cJSON *st  = cJSON_GetObjectItemCaseSensitive(fd, "start_ms");
        const cJSON *en  = cJSON_GetObjectItemCaseSensitive(fd, "end_ms");
        const cJSON *tt  = cJSON_GetObjectItemCaseSensitive(fd, "total_ms");
        const cJSON *dp  = cJSON_GetObjectItemCaseSensitive(fd, "depth_lu");

        /* A different LOUDNESS_FADE_VERSION is dropped for the same
         * reason a different LOUDNESS_VERSION is: a fade found by other
         * rules. Nothing else in the record goes with it. */
        if (cJSON_IsNumber(ver) && ver->valueint == LOUDNESS_FADE_VERSION &&
            cJSON_IsBool(hf)) {
            out->fade.present  = true;
            out->fade.has_fade = cJSON_IsTrue(hf);
            out->fade.total_ms = cJSON_IsNumber(tt) ? (uint32_t)tt->valuedouble : 0;
            const cJSON *ae = cJSON_GetObjectItemCaseSensitive(fd, "audio_end_ms");
            /* Missing or past the end reads as "no silence after it",
             * which is what the writer means by an unknown. */
            out->fade.audio_end_ms = cJSON_IsNumber(ae) ? (uint32_t)ae->valuedouble
                                                        : out->fade.total_ms;
            if (out->fade.audio_end_ms > out->fade.total_ms) {
                out->fade.audio_end_ms = out->fade.total_ms;
            }
            if (out->fade.has_fade) {
                out->fade.start_ms = cJSON_IsNumber(st) ? (uint32_t)st->valuedouble : 0;
                out->fade.end_ms   = cJSON_IsNumber(en) ? (uint32_t)en->valuedouble : 0;
                out->fade.depth_lu = cJSON_IsNumber(dp) ? (float)dp->valuedouble : 0.0f;
                /* A fade that ends before it starts, or past the end of
                 * the track, is a damaged record, not a fade. Demoted to
                 * absent rather than to "no fade", so the next play looks
                 * again instead of the crossfade believing a definite no. */
                if (!cJSON_IsNumber(st) || !cJSON_IsNumber(en) ||
                    out->fade.end_ms <= out->fade.start_ms ||
                    out->fade.end_ms > out->fade.total_ms) {
                    memset(&out->fade, 0, sizeof(out->fade));
                }
            }
        }
    }

    const cJSON *cs = cJSON_GetObjectItemCaseSensitive(root, "cue_start");
    if (cJSON_IsObject(cs)) {                                       /* 6179 */
        const cJSON *sc = cJSON_GetObjectItemCaseSensitive(cs, "sec");
        const cJSON *of = cJSON_GetObjectItemCaseSensitive(cs, "off");
        const cJSON *ce = cJSON_GetObjectItemCaseSensitive(cs, "cs");
        const cJSON *sm = cJSON_GetObjectItemCaseSensitive(cs, "sample");
        if (cJSON_IsNumber(sc) && cJSON_IsNumber(of) &&
            cJSON_IsNumber(ce) && cJSON_IsNumber(sm) && sm->valuedouble >= 0) {
            out->cue_start.present = true;
            out->cue_start.sec    = (uint32_t)sc->valuedouble;
            out->cue_start.off    = (int64_t)of->valuedouble;
            out->cue_start.cs     = (uint32_t)ce->valuedouble;
            out->cue_start.sample = (uint64_t)sm->valuedouble;
        }
    }

    const cJSON *tr = cJSON_GetObjectItemCaseSensitive(root, "audio_track");
    if (cJSON_IsObject(tr)) {                                       /* 10005 */
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(tr, "id");
        const cJSON *la = cJSON_GetObjectItemCaseSensitive(tr, "lang");
        if (cJSON_IsNumber(id) && id->valuedouble >= 1 && id->valuedouble <= UINT32_MAX) {
            out->audio_track.present = true;
            out->audio_track.id = (uint32_t)id->valuedouble;
            if (cJSON_IsString(la) && strlen(la->valuestring) < sizeof(out->audio_track.lang)) {
                strcpy(out->audio_track.lang, la->valuestring);
            }
        }
    }

    ok = out->waveform.present || out->loudness.present || out->art.ext[0] ||   /* 8056 */
         out->art.present || out->format.present ||
         out->tags.present || out->index.present ||
         out->attempts.present || out->fade.present ||
         out->cue_start.present || out->audio_track.present;

done:
    cJSON_Delete(root);
    return ok;
}

/* EMPTY is a record with nothing in it; NOT_IT is no file, or one about another
 * track; NOT_JSON is one cut short. */
typedef enum { FOUND, EMPTY, NOT_IT, NOT_JSON } loaded_t;
static loaded_t load_from(const char *cache_path, const struct stat *st, replaygain_t *out);

bool replaygain_load(const char *path, replaygain_t *out)
{
    if (!path || !out) return false;

    /*
     * Cleared before anything can fail, so a false return leaves a
     * readable all-absent record rather than whatever the caller's
     * stack had. parse_line() clears it again on the way to a hit,
     * which costs a memset nobody notices and means no caller has to
     * remember that the struct is only valid when the bool is true --
     * the kind of rule that holds right up until one call site forgets
     * and reads a present flag out of uninitialised memory.
     */
    memset(out, 0, sizeof(*out));

    struct stat st;
    if (rg_stat(path, &st) != 0) return false;

    char cache_path[600];
    if (!sidecar_path(path, cache_path, sizeof(cache_path))) {
        ESP_LOGW(TAG, "sidecar path too long for %s", path);
        return false;
    }
    const loaded_t l = load_from(cache_path, &st, out);
    /* 10023: the backup is for a sidecar that does not parse, and for nothing
     * else: not where there is none, which may have been deleted. */
    if (l != NOT_JSON) return l == FOUND;
    const size_t n = strlen(cache_path);
    if (n + sizeof(BACKUP) > sizeof(cache_path)) return false;
    strcpy(cache_path + n, BACKUP);
    return load_from(cache_path, &st, out) == FOUND;
}

/*
 * The last line of `buf` that is a whole record of this file. Backwards: a torn
 * final line, power lost mid-append, does not parse and the one before it is
 * used, which is the whole reason every line repeats the staleness key.
 */
static loaded_t last_line(char *buf, size_t got, const struct stat *st, replaygain_t *out)
{
    bool json = false;
    char *end = buf + got;
    while (end > buf) {
        char *start = end;
        while (start > buf && start[-1] != '\n') start--;
        *end = '\0';                    /* on its newline, or after the last */
        if (end > start) {
            bool its = false;
            if (parse_line(start, (uint32_t)st->st_size, (int64_t)st->st_mtime, out, &its)) return FOUND;
            /* A choice given up can leave a record of nothing. The line before
             * it still has the choice, and is not to be asked. */
            if (its) return EMPTY;
            if (!json) {
                cJSON *any = cJSON_Parse(start);
                json = cJSON_IsObject(any);
                cJSON_Delete(any);
            }
        }
        if (start == buf) break;
        end = start - 1;
    }
    return json ? NOT_IT : NOT_JSON;
}

static loaded_t load_from(const char *cache_path, const struct stat *st, replaygain_t *out)
{
    FILE *f = storage_io_open(cache_path, "rb");
    if (!f) return NOT_IT;             /* ordinary: nothing cached yet */
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);

    /* The end of it, where the current line is; all of it if that has none. */
    loaded_t l = size < 0 ? NOT_IT : NOT_JSON;
    for (long want = REPLAYGAIN_READ_TAIL; size > 0 && l != FOUND && l != EMPTY; want = REPLAYGAIN_MAX_BYTES) {
        const long n = size < want ? size : want;
        char *buf = heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf || fseek(f, size - n, SEEK_SET) != 0) {
            free(buf);
            l = NOT_IT;
            break;
        }
        const size_t got = fread(buf, 1, (size_t)n, f);
        buf[got] = '\0';
        char *from = buf;
        if (n < size) {                 /* it begins in the middle of a line */
            from = memchr(buf, '\n', got);
            from = from ? from + 1 : buf + got;
        }
        l = last_line(from, got - (size_t)(from - buf), st, out);
        free(buf);
        if (n == size || want == REPLAYGAIN_MAX_BYTES) break;
    }
    storage_io_close(f);
    const bool found = l == FOUND;

    if (found) {
        /* u-defeatist-0038: what is in it, not "waveform only" for a
         * record poddl wrote with nothing but its picture's name. */
        ESP_LOGI(TAG, "sidecar: %s:%s%s%s%s%s", cache_path,
                 out->waveform.present ? " waveform" : "",
                 out->loudness.present ? " loudness" : "",
                 out->index.present ? " seek-table" : "",
                 out->format.present ? " length" : "",
                 (out->art.present || out->art.ext[0]) ? " art" : "");
    }
    return l;
}

/* Same edge-based max-per-bucket rule framewalk.c's resample() uses.
 * Max rather than mean: a mean over several source columns turns a
 * transient into a bump, and the transient is what makes one track's
 * shape recognisable from another's. */
static void resample_levels(const uint8_t *src, int n, uint8_t *dst, int cols)
{
    for (int c = 0; c < cols; c++) {
        const uint32_t a = (uint32_t)(((uint64_t)c * (uint32_t)n) / (uint32_t)cols);
        uint32_t b = (uint32_t)(((uint64_t)(c + 1) * (uint32_t)n) / (uint32_t)cols);
        if (b <= a) b = a + 1;
        if (b > (uint32_t)n) b = (uint32_t)n;

        uint8_t m = 0;
        for (uint32_t i = a; i < b; i++) if (src[i] > m) m = src[i];
        dst[c] = m;
    }
}


typedef enum { PUT_NONE, PUT_HALF, PUT_ALL } put_result_t;

/* `line` into a file: after what it has ("ab") or as all of it ("wb"), and on a
 * line of its own if what it has is cut short. PUT_NONE: it could not be opened,
 * and is as it was. */
static put_result_t put_line(const char *file, const char *mode, bool torn, const char *line, size_t len)
{
    FILE *f = storage_io_open(file, mode);
    if (!f) return PUT_NONE;
    const bool wrote = (!torn || fputc('\n', f) != EOF) &&
                       fwrite(line, 1, len, f) == len && fputc('\n', f) != EOF &&
                       REPLAYGAIN_ON_DISK(f, file);
    return storage_io_close(f) == 0 && wrote ? PUT_ALL : PUT_HALF;
}

/* Its size, -1 if there is none; and whether it ends in the middle of a line, or
 * is not lines of JSON at all. */
static long look(const char *file, bool *torn, bool *foreign)
{
    *torn = *foreign = false;
    FILE *f = storage_io_open(file, "rb");
    if (!f) return -1;
    const int first = fgetc(f);
    long size = 0;
    if (first != EOF && fseek(f, -1, SEEK_END) == 0) {
        *torn = fgetc(f) != '\n';
        size = ftell(f);
        *foreign = first != '{' && first != '\n';
    }
    storage_io_close(f);
    return size;
}

/*
 * Start the sidecar again with this one line: it is full, or is not ours. The one
 * time that what it has is overwritten, and so the one time with a backup: the
 * line goes there first, then here in place, and the backup is removed. Stopped
 * anywhere, one of the two is whole. `path` has room for BACKUP.
 */
static put_result_t start_again(char *path, const char *line, size_t len)
{
    const size_t end = strlen(path);
    strcpy(path + end, BACKUP);
    put_result_t put = put_line(path, "wb", false, line, len);
    if (put == PUT_ALL) {
        path[end] = '\0';
        put = put_line(path, "wb", false, line, len);
        strcpy(path + end, BACKUP);
        /* Half of it in the sidecar: the backup has the rest. */
        if (put != PUT_HALF) remove(path);
    } else if (put == PUT_HALF) {
        remove(path);
    }
    path[end] = '\0';
    return put;
}

/*
 * Serialise `rg` and append it to the sidecar: its last line is what counts.
 *
 * Read-modify-write is the caller's job: it loads, overlays its own
 * section and hands the whole thing here. That keeps the merge in one
 * obvious place per section rather than inside a writer that would have
 * to know which fields it was allowed to touch.
 */
static esp_err_t append_record(const char *path, const replaygain_t *rg,
                               uint32_t filesize, int64_t mtime)
{
    char cache_path[600];
    if (!sidecar_path(path, cache_path, sizeof(cache_path))) {
        ESP_LOGW(TAG, "sidecar path too long for %s; not caching", path);
        return ESP_ERR_INVALID_SIZE;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;

    cJSON_AddNumberToObject(root, "format_version", REPLAYGAIN_FORMAT_VERSION);
    cJSON_AddNumberToObject(root, "filesize", (double)filesize);
    cJSON_AddNumberToObject(root, "mtime", (double)mtime);

    if (rg->waveform.present && rg->waveform.columns > 0) {
        cJSON *wf = cJSON_AddObjectToObject(root, "waveform");
        if (wf) {
            cJSON_AddNumberToObject(wf, "sec", (double)rg->waveform.sec);
            cJSON_AddNumberToObject(wf, "columns", rg->waveform.columns);

            char *b64 = malloc(((size_t)rg->waveform.columns + 2) / 3 * 4 + 1);
            if (b64) {
                if (b64_encode(rg->waveform.level,
                               (size_t)rg->waveform.columns, b64,
                               ((size_t)rg->waveform.columns + 2) / 3 * 4 + 1)) {
                    cJSON_AddStringToObject(wf, "level", b64);
                }
                free(b64);
            }
        }
    }

    if (rg->art.present || rg->art.ext[0]) {                        /* 8056 */
        cJSON *ar = cJSON_AddObjectToObject(root, "art");
        if (ar) {
            if (rg->art.present) cJSON_AddBoolToObject(ar, "has_art", rg->art.has_art);
            if (!rg->art.has_art && rg->art.ext[0])                 /* 8055 */
                cJSON_AddStringToObject(ar, "ext", rg->art.ext);
            if (rg->art.has_art) {
                cJSON_AddNumberToObject(ar, "offset", (double)rg->art.offset);
                cJSON_AddNumberToObject(ar, "length", (double)rg->art.length);
            }
        }
    }

    if (rg->format.present) {
        cJSON *fm = cJSON_AddObjectToObject(root, "format");
        if (fm) {
            cJSON_AddNumberToObject(fm, "sec", (double)rg->format.sec);
            cJSON_AddNumberToObject(fm, "sample_rate", (double)rg->format.sample_rate);
            cJSON_AddNumberToObject(fm, "channels", (double)rg->format.channels);
            cJSON_AddNumberToObject(fm, "kbps", (double)rg->format.kbps);
            if (rg->format.codec[0]) {
                cJSON_AddStringToObject(fm, "codec", rg->format.codec);
            }
            if (rg->format.has_gapless) {
                cJSON_AddNumberToObject(fm, "enc_delay", (double)rg->format.enc_delay);
                cJSON_AddNumberToObject(fm, "enc_padding", (double)rg->format.enc_padding);
            }
        }
    }

    if (rg->tags.present) {
        cJSON *tg = cJSON_AddObjectToObject(root, "tags");
        if (tg) {
            /* Written even when empty: a track with no title tag is a
             * fact, and omitting the key would make it look unread. */
            cJSON_AddStringToObject(tg, "title", rg->tags.title);
            cJSON_AddStringToObject(tg, "artist", rg->tags.artist);
            cJSON_AddStringToObject(tg, "album", rg->tags.album);
        }
    }

    if (rg->index.present && rg->index.count > 0) {
        cJSON *ix = cJSON_AddObjectToObject(root, "index");
        if (ix) {
            cJSON_AddNumberToObject(ix, "spacing_sec",
                                    (double)rg->index.spacing_sec);
            cJSON *of = cJSON_AddArrayToObject(ix, "offset");
            cJSON *sa = cJSON_AddArrayToObject(ix, "sample");
            for (int k = 0; of && sa && k < rg->index.count; k++) {
                cJSON_AddItemToArray(of, cJSON_CreateNumber((double)rg->index.offset[k]));
                cJSON_AddItemToArray(sa, cJSON_CreateNumber((double)rg->index.sample[k]));
            }
        }
    }

    if (rg->attempts.present) {
        cJSON *at = cJSON_AddObjectToObject(root, "attempts");
        if (at) {
            cJSON_AddNumberToObject(at, "abandoned",
                                    (double)rg->attempts.abandoned);
        }
    }

    if (rg->loudness.present) {
        cJSON *ld = cJSON_AddObjectToObject(root, "loudness");
        if (ld) {
            cJSON_AddNumberToObject(ld, "version", LOUDNESS_VERSION);
            cJSON_AddNumberToObject(ld, "integrated_lufs",
                                    (double)rg->loudness.integrated_lufs);
            cJSON_AddNumberToObject(ld, "sample_peak_dbfs",
                                    (double)rg->loudness.sample_peak_dbfs);
            cJSON_AddNumberToObject(ld, "blocks", (double)rg->loudness.blocks);
        }
    }

    if (rg->fade.present) {
        cJSON *fd = cJSON_AddObjectToObject(root, "fade");
        if (fd) {
            cJSON_AddNumberToObject(fd, "version", LOUDNESS_FADE_VERSION);
            cJSON_AddBoolToObject(fd, "has_fade", rg->fade.has_fade);
            cJSON_AddNumberToObject(fd, "total_ms", (double)rg->fade.total_ms);
            cJSON_AddNumberToObject(fd, "audio_end_ms", (double)rg->fade.audio_end_ms);
            if (rg->fade.has_fade) {
                cJSON_AddNumberToObject(fd, "start_ms", (double)rg->fade.start_ms);
                cJSON_AddNumberToObject(fd, "end_ms", (double)rg->fade.end_ms);
                /* One decimal. The detector's own resolution is a
                 * 100 ms block and 0.01 LU, and cJSON would otherwise
                 * print a float's full double expansion. */
                cJSON_AddNumberToObject(fd, "depth_lu",
                                        (double)lrintf(rg->fade.depth_lu * 10.0f) / 10.0);
            }
        }
    }

    if (rg->cue_start.present) {                                    /* 6179 */
        cJSON *cs = cJSON_AddObjectToObject(root, "cue_start");
        if (cs) {
            cJSON_AddNumberToObject(cs, "sec", (double)rg->cue_start.sec);
            cJSON_AddNumberToObject(cs, "off", (double)rg->cue_start.off);
            cJSON_AddNumberToObject(cs, "cs", (double)rg->cue_start.cs);
            cJSON_AddNumberToObject(cs, "sample", (double)rg->cue_start.sample);
        }
    }

    if (rg->audio_track.present) {                                  /* 10005 */
        cJSON *tr = cJSON_AddObjectToObject(root, "audio_track");
        if (tr) {
            cJSON_AddNumberToObject(tr, "id", (double)rg->audio_track.id);
            if (rg->audio_track.lang[0]) cJSON_AddStringToObject(tr, "lang", rg->audio_track.lang);
        }
    }

    char *line = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!line) return ESP_ERR_NO_MEM;

    /*
     * 10024: APPENDED, as settings.c does it, and up to 64 KB.
     *
     * One open, one write, one close, and nothing that is there is touched: a
     * save cut short costs that save, and the line before it is the record. Each
     * line is the whole merged record, so the last is all that is needed.
     *
     * For a time the file was one line, written over. What spoke for that was a
     * card with six lines, four of them of old formats. Those are passed over
     * by the reader, and go when the file is full and is started again; what
     * spoke against it is that every save put the only copy at risk.
     */
    const size_t len = strlen(line);
    const size_t end = strlen(cache_path);
    if (end + sizeof(BACKUP) > sizeof(cache_path)) {
        cJSON_free(line);
        ESP_LOGW(TAG, "sidecar path too long for %s; not caching", path);
        return ESP_ERR_INVALID_SIZE;
    }
    const int64_t t0 = esp_timer_get_time();
    bool torn, foreign;
    const long size = look(cache_path, &torn, &foreign);
    const bool again = foreign || size + (long)len + 2 > REPLAYGAIN_MAX_BYTES;
    put_result_t put;
    if (again) {
        put = start_again(cache_path, line, len);
    } else {
        put = put_line(cache_path, "ab", torn, line, len);
        if (put == PUT_ALL && (torn || size == 0)) {
            /* It may have been cut short as it was started again. It has a whole
             * line now, and the backup is an old one. */
            strcpy(cache_path + end, BACKUP);
            remove(cache_path);
            cache_path[end] = '\0';
        }
    }
    cJSON_free(line);

    if (put != PUT_ALL) {
        ESP_LOGW(TAG, "could not write %s", cache_path);
        return ESP_FAIL;
    }

    /* One of these lands next to every track played. The dot keeps them
     * out of this program's own listings; this keeps them out of the
     * file browser on whatever the card gets plugged into next. */
    if (size < 0) storage_mark_hidden(cache_path);

    ESP_LOGI(TAG, "sidecar %s: %s (%u bytes, %u ms)", again ? "started again" : "written", cache_path,
             (unsigned)(len + 1), (unsigned)((esp_timer_get_time() - t0) / 1000));
    return ESP_OK;
}

/* Load current state, or start an empty one, so a save of one section
 * carries the other section forward instead of dropping it. */
static void load_or_empty(const char *path, uint32_t filesize, int64_t mtime,
                          replaygain_t *rg)
{
    if (!replaygain_load(path, rg)) {
        memset(rg, 0, sizeof(*rg));
    }
    rg->filesize = filesize;
    rg->mtime = mtime;
}

esp_err_t replaygain_save_waveform(const char *path, const uint8_t *level,
                                   int columns, uint32_t sec)
{
    if (!path || !level || columns <= 0) return ESP_ERR_INVALID_ARG;

    struct stat st;
    if (rg_stat(path, &st) != 0) {
        ESP_LOGW(TAG, "stat failed for %s; not caching", path);
        return ESP_FAIL;
    }

    replaygain_t rg;
    load_or_empty(path, (uint32_t)st.st_size, (int64_t)st.st_mtime, &rg);

    rg.waveform.present = true;
    rg.waveform.sec = sec;

    if (columns > REPLAYGAIN_COLUMNS) {
        rg.waveform.columns = REPLAYGAIN_COLUMNS;
        resample_levels(level, columns, rg.waveform.level, REPLAYGAIN_COLUMNS);
    } else {
        /*
         * Stored at its own width rather than stretched to the panel.
         * The UI knows how wide the bar is and this does not; padding
         * here would bake in silence the track does not contain.
         */
        rg.waveform.columns = columns;
        memcpy(rg.waveform.level, level, (size_t)columns);
    }

    return append_record(path, &rg, (uint32_t)st.st_size,
                         (int64_t)st.st_mtime);
}

esp_err_t replaygain_save_loudness(const char *path, float integrated_lufs,
                                   float sample_peak_dbfs, uint32_t blocks)
{
    if (!path) return ESP_ERR_INVALID_ARG;

    struct stat st;
    if (rg_stat(path, &st) != 0) {
        ESP_LOGW(TAG, "stat failed for %s; not caching loudness", path);
        return ESP_FAIL;
    }

    replaygain_t rg;
    load_or_empty(path, (uint32_t)st.st_size, (int64_t)st.st_mtime, &rg);

    rg.loudness.present = true;
    rg.loudness.integrated_lufs = integrated_lufs;
    rg.loudness.sample_peak_dbfs = sample_peak_dbfs;
    rg.loudness.blocks = blocks;

    const esp_err_t err = append_record(path, &rg, (uint32_t)st.st_size,
                                        (int64_t)st.st_mtime);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "loudness: %.2f LUFS, peak %.2f dBFS, %" PRIu32
                      " gated blocks",
                 (double)integrated_lufs, (double)sample_peak_dbfs, blocks);
    }
    return err;
}

bool replaygain_choose_track(replaygain_t *rg, uint32_t id, const char *lang)
{
    if (!rg || (rg->audio_track.present ? rg->audio_track.id : 0) == id) return false;
    memset(&rg->audio_track, 0, sizeof(rg->audio_track));
    if (id) {
        rg->audio_track.present = true;
        rg->audio_track.id = id;
        snprintf(rg->audio_track.lang, sizeof(rg->audio_track.lang), "%s", lang ? lang : "");
    }
    memset(&rg->waveform, 0, sizeof(rg->waveform));
    memset(&rg->loudness, 0, sizeof(rg->loudness));
    memset(&rg->format, 0, sizeof(rg->format));
    memset(&rg->index, 0, sizeof(rg->index));
    memset(&rg->attempts, 0, sizeof(rg->attempts));
    memset(&rg->fade, 0, sizeof(rg->fade));
    memset(&rg->cue_start, 0, sizeof(rg->cue_start));
    return true;
}

float replaygain_gain_db(const replaygain_loudness_t *l)
{
    if (!l || !l->present) return 0.0f;

    float g = LOUDNESS_REFERENCE_LUFS - l->integrated_lufs;

    if (g > 0.0f) {
        /* Headroom the peak leaves. A peak of -3 dBFS can take +2 dB
         * before it reaches -1. Only ever reduces the boost; a track
         * with no headroom gets none. */
        float room = -l->sample_peak_dbfs - REPLAYGAIN_HEADROOM_DB;
        if (room < 0.0f) room = 0.0f;
        if (g > room) g = room;
        if (g > REPLAYGAIN_MAX_BOOST_DB) g = REPLAYGAIN_MAX_BOOST_DB;
    }
    return g;
}

/* ------------------------------------------------------------------ */
/* v3 sections. See replaygain.h -- nothing calls these yet.           */

/* Every saver is the same three steps: stat for the key, load-or-empty
 * so the other sections survive, overlay one section, append. Written
 * out per section rather than behind a generic setter because the
 * overlay is the only part that differs and a callback taking a void*
 * would hide exactly the field assignments worth reading. */
#define RG_SAVE_PROLOGUE(fail)                                            \
    struct stat st;                                                       \
    if (rg_stat(path, &st) != 0) {                                           \
        ESP_LOGW(TAG, "stat failed for %s; " fail, path);                 \
        return ESP_FAIL;                                                  \
    }                                                                     \
    replaygain_t rg;                                                      \
    load_or_empty(path, (uint32_t)st.st_size, (int64_t)st.st_mtime, &rg)

#define RG_SAVE_APPEND()                                                  \
    append_record(path, &rg, (uint32_t)st.st_size, (int64_t)st.st_mtime)

esp_err_t replaygain_save_art(const char *path, bool has_art,
                              uint32_t offset, uint32_t length)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    /* A cover at a location with no bytes is not a cover. Refused here
     * rather than written and rejected on the way back in. */
    if (has_art && length == 0) return ESP_ERR_INVALID_ARG;

    RG_SAVE_PROLOGUE("not caching art");
    rg.art.present = true;
    rg.art.has_art = has_art;
    rg.art.offset  = has_art ? offset : 0;
    rg.art.length  = has_art ? length : 0;
    if (has_art) rg.art.ext[0] = '\0';             /* 8055: one or the other */
    return RG_SAVE_APPEND();
}

/* 8056: the picture beside the file, by name, as the downloader fetched
 * it -- without saying whether the file has one of its own, which nobody
 * has looked at yet. */
esp_err_t replaygain_save_art_ext(const char *path, const char *name)
{
    if (!path || !name || !name[0] || strchr(name, '/') ||
        strlen(name) >= REPLAYGAIN_ART_EXT_MAX) return ESP_ERR_INVALID_ARG;
    RG_SAVE_PROLOGUE("not recording the picture");
    if (rg.art.present && rg.art.has_art) return ESP_OK;    /* the file's own wins */
    snprintf(rg.art.ext, sizeof(rg.art.ext), "%s", name);
    return RG_SAVE_APPEND();
}

esp_err_t replaygain_save_format(const char *path,
                                 const replaygain_format_t *fmt)
{
    if (!path || !fmt) return ESP_ERR_INVALID_ARG;

    RG_SAVE_PROLOGUE("not caching format");
    rg.format = *fmt;
    rg.format.present = true;
    return RG_SAVE_APPEND();
}

esp_err_t replaygain_save_tags(const char *path, const char *title,
                               const char *artist, const char *album)
{
    if (!path) return ESP_ERR_INVALID_ARG;

    RG_SAVE_PROLOGUE("not caching tags");
    rg.tags.present = true;
    snprintf(rg.tags.title,  sizeof(rg.tags.title),  "%s", title  ? title  : "");
    snprintf(rg.tags.artist, sizeof(rg.tags.artist), "%s", artist ? artist : "");
    snprintf(rg.tags.album,  sizeof(rg.tags.album),  "%s", album  ? album  : "");
    return RG_SAVE_APPEND();
}

esp_err_t replaygain_save_index(const char *path, const uint32_t *offset,
                                const uint32_t *sample, int count,
                                uint32_t spacing_sec)
{
    if (!path || !offset || !sample || count <= 0 || !spacing_sec) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count > REPLAYGAIN_INDEX_MAX) count = REPLAYGAIN_INDEX_MAX;

    RG_SAVE_PROLOGUE("not caching index");
    rg.index.present = true;
    rg.index.count = count;
    rg.index.spacing_sec = spacing_sec;
    memcpy(rg.index.offset, offset, (size_t)count * sizeof(uint32_t));
    memcpy(rg.index.sample, sample, (size_t)count * sizeof(uint32_t));
    return RG_SAVE_APPEND();
}

esp_err_t replaygain_note_abandoned(const char *path)
{
    if (!path) return ESP_ERR_INVALID_ARG;

    RG_SAVE_PROLOGUE("not counting abandonment");
    /* Increment whatever was there. load_or_empty() zeroed it if there
     * was nothing, so a first abandonment lands at 1. */
    const uint32_t was = rg.attempts.present ? rg.attempts.abandoned : 0;
    rg.attempts.present = true;
    rg.attempts.abandoned = was + 1;
    return RG_SAVE_APPEND();
}

esp_err_t replaygain_write(const char *path, const replaygain_t *rg)
{
    if (!path || !rg) return ESP_ERR_INVALID_ARG;

    struct stat st;
    if (rg_stat(path, &st) != 0) {
        ESP_LOGW(TAG, "stat failed for %s; not writing", path);
        return ESP_FAIL;
    }
    /* The key is taken fresh rather than from the record: a caller may
     * have held it across a whole track, and a file replaced underneath
     * it should not be written a record about the old one. */
    /*
     * 8056: a record that knows nothing of the picture keeps the name
     * already on the card. The player holds its record from the start of
     * a track; an episode played while it downloaded (8050) began with
     * no file and so no record, and the downloader wrote the episode's
     * picture into the sidecar after (replaygain_save_art_ext()). Written
     * whole, the player's record would take that name away.
     */
    if (!rg->art.present && !rg->art.ext[0]) {
        replaygain_t *old = malloc(sizeof(*old));
        replaygain_t *merged = old ? malloc(sizeof(*merged)) : NULL;
        if (old && merged && replaygain_load(path, old) && old->art.ext[0]) {
            memcpy(merged, rg, sizeof(*merged));
            merged->art = old->art;
            const esp_err_t err = append_record(path, merged, (uint32_t)st.st_size,
                                                (int64_t)st.st_mtime);
            free(merged);
            free(old);
            return err;
        }
        free(merged);
        free(old);
    }
    return append_record(path, rg, (uint32_t)st.st_size,
                         (int64_t)st.st_mtime);
}
