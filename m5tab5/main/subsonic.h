/*
 * subsonic.h -- the Subsonic API, which Navidrome and others speak: the
 * address of a request, and what is in an answer.
 *
 * 10027. A listener's own music server. Asked by GET, with the user, a
 * token and its salt in the address, and answered in XML, whose facts are
 * all attributes:
 *
 *     <subsonic-response status="ok" ...>
 *       <album id="..." name="..." artist="...">
 *         <song id="..." title="..." track="1" suffix="flac" .../>
 *
 * THE TOKEN is md5(password + salt), since 1.13.0 of the protocol. It
 * stands for the password for as long as the salt does, so a caller keeps
 * the pair and not the password. That also makes it a secret, and it is in
 * every address made here: subsonic_shown() is what may be logged.
 *
 * AN ERROR IS A 200. A refused password, or a song that is gone, comes as
 * "200 OK" with status="failed" and an <error code=...> inside.
 *
 * subsonic_next() goes from start tag to start tag and knows each one's
 * parent, for the names repeat: an album's <song> has <artists> in it, and
 * a search has <artist> beside <album>. It is no XML parser: no text, no
 * namespaces, no DTD. A document that ends early ends there.
 *
 * NO FREERTOS AND NO ALLOCATION, so subsonictest covers all of it. C++
 * takes it as well.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The first with tokens. A server refuses a client newer than itself
 * (code 30), so it is not the newest. */
#define SUBSONIC_VERSION    "1.13.0"
#define SUBSONIC_BASE_MAX   256
#define SUBSONIC_HEX        33          /* a token or a salt, with its end */
#define SUBSONIC_DEPTH      16

/* ------------------------------------------------------------------ */
/* MD5, RFC 1321: whole messages, as passwords are.                     */

static inline void subsonic_md5_block(uint32_t h[4], const uint8_t *p)
{
    static const uint8_t r[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    static const uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) % 16; }
        else             { f = c ^ (b | ~d);       g = (7 * i) % 16; }
        f += a + k[i] + w[g];
        a = d;
        d = c;
        c = b;
        const int s = r[(i / 16) * 4 + i % 4];
        b += f << s | f >> (32 - s);
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
}

/* md5(a + b), in lower-case hex. */
static inline void subsonic_md5(const char *a, const char *b, char hex[SUBSONIC_HEX])
{
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    const size_t na = strlen(a), n = na + strlen(b);
    uint8_t p[64];
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        p[at++] = (uint8_t)(i < na ? a[i] : b[i - na]);
        if (at == 64) {
            subsonic_md5_block(h, p);
            at = 0;
        }
    }
    p[at++] = 0x80;
    if (at > 56) {
        memset(p + at, 0, 64 - at);
        subsonic_md5_block(h, p);
        at = 0;
    }
    memset(p + at, 0, 56 - at);
    const uint64_t bits = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++) p[56 + i] = (uint8_t)(bits >> (8 * i));
    subsonic_md5_block(h, p);
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        const uint8_t v = (uint8_t)(h[i / 4] >> (8 * (i % 4)));
        hex[2 * i] = d[v >> 4];
        hex[2 * i + 1] = d[v & 15];
    }
    hex[32] = '\0';
    memset(p, 0, sizeof(p));            /* the password was in it */
}

/* ------------------------------------------------------------------ */
/* Addresses.                                                          */

/* A host on the listener's own network, by its look: no dot, ".local" and
 * its like, or a private IPv4. */
static inline bool subsonic_at_home(const char *host, size_t n)
{
    static const char *const ends[] = { ".local", ".lan", ".home", ".internal", ".home.arpa" };
    if (!memchr(host, '.', n)) return true;
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) {
        const size_t e = strlen(ends[i]);
        if (n > e && !memcmp(host + n - e, ends[i], e)) return true;
    }
    unsigned v[4] = { 0, 0, 0, 0 };
    int part = 0, digits = 0;
    for (size_t i = 0; i < n; i++) {
        if (host[i] == '.' && digits && part < 3) {
            part++;
            digits = 0;
        } else if (host[i] >= '0' && host[i] <= '9' && digits < 3) {
            v[part] = v[part] * 10 + (unsigned)(host[i] - '0');
            digits++;
        } else {
            return false;
        }
    }
    if (part != 3 || !digits) return false;
    return v[0] == 10 || v[0] == 127 || (v[0] == 192 && v[1] == 168) ||
           (v[0] == 172 && v[1] >= 16 && v[1] <= 31) || (v[0] == 169 && v[1] == 254);
}

/* What a listener typed as the server's address, made into the one to ask:
 * "192.168.1.5:4533/" is "http://192.168.1.5:4533". Without a scheme it is
 * https, but http at home, where few have a certificate. False if it is no
 * such address: a user in it, a query, a space, another scheme. */
static inline bool subsonic_base(const char *typed, char *out, size_t cap)
{
    if (cap) out[0] = '\0';
    size_t scheme = 0;
    if (!strncmp(typed, "http://", 7)) scheme = 7;
    else if (!strncmp(typed, "https://", 8)) scheme = 8;
    else if (strstr(typed, "://")) return false;
    const char *host = typed + scheme;
    for (const char *p = host; *p; p++)
        if ((unsigned char)*p <= ' ' || (unsigned char)*p >= 0x7f || strchr("?#@\"<>\\", *p)) return false;
    const size_t hn = strcspn(host, ":/");
    if (!hn) return false;
    size_t n = strlen(host);
    while (n && host[n - 1] == '/') n--;
    if (n > 5 && !memcmp(host + n - 5, "/rest", 5)) n -= 5;
    const char *s = scheme == 7 ? "http://" : scheme == 8 ? "https://" : subsonic_at_home(host, hn) ? "http://" : "https://";
    const int w = snprintf(out, cap, "%s%.*s", s, (int)n, host);
    if (w > 0 && (size_t)w < cap) return true;
    if (cap) out[0] = '\0';
    return false;
}

/* `s` in a query. False if it does not fit. */
static inline bool subsonic_urlenc(const char *s, char *out, size_t cap)
{
    static const char d[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("-_.~", c);
        if (n + (plain ? 1 : 3) >= cap) return false;
        if (plain) {
            out[n++] = (char)c;
        } else {
            out[n++] = '%';
            out[n++] = d[c >> 4];
            out[n++] = d[c & 15];
        }
    }
    if (n >= cap) return false;
    out[n] = '\0';
    return true;
}

/* A request: `method` as "getAlbum"; `name` and `value`, NULL for neither,
 * the one thing it is about; `more` as it is, "" or "&size=100". The user
 * and the value are encoded here. False if it does not fit. */
static inline bool subsonic_url(char *out, size_t cap, const char *base, const char *user, const char *token,
                                const char *salt, const char *method, const char *name, const char *value, const char *more)
{
    if (!cap) return false;
    size_t n = 0;
    int w = snprintf(out, cap, "%s/rest/%s.view?v=" SUBSONIC_VERSION "&c=Defeatist&t=%s&s=%s&u=", base, method, token, salt);
    if (w < 0 || (size_t)w >= cap) return false;
    n = (size_t)w;
    if (!subsonic_urlenc(user, out + n, cap - n)) return false;
    n += strlen(out + n);
    if (name) {
        w = snprintf(out + n, cap - n, "&%s=", name);
        if (w < 0 || (size_t)w >= cap - n) return false;
        n += (size_t)w;
        if (!subsonic_urlenc(value, out + n, cap - n)) return false;
        n += strlen(out + n);
    }
    w = snprintf(out + n, cap - n, "%s", more);
    return w >= 0 && (size_t)w < cap - n;
}

/* How much of an address may be shown: up to its query, which has the
 * token. For "%.*s". */
static inline int subsonic_shown(const char *url) { return (int)strcspn(url, "?"); }

/* ------------------------------------------------------------------ */
/* Answers.                                                            */

typedef struct { const char *s; size_t n; } subsonic_str_t;

typedef struct {
    const char *p, *end;
    subsonic_str_t name, parent;        /* of the tag it is at */
    subsonic_str_t attrs;
    subsonic_str_t open[SUBSONIC_DEPTH];
    int depth;                          /* tags open around the next one */
} subsonic_doc_t;

static inline bool subsonic_is(subsonic_str_t a, const char *b)
{
    return a.n == strlen(b) && !memcmp(a.s, b, a.n);
}

static inline bool subsonic_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* To just after `mark`, or to the end. */
static inline void subsonic_skip(subsonic_doc_t *d, const char *mark)
{
    const size_t n = strlen(mark);
    while ((size_t)(d->end - d->p) >= n && memcmp(d->p, mark, n)) d->p++;
    d->p = (size_t)(d->end - d->p) >= n ? d->p + n : d->end;
}

/* On to the next start tag: its name, its parent's, its attributes. */
static inline bool subsonic_next(subsonic_doc_t *d)
{
    while (d->p < d->end) {
        if (*d->p != '<') {
            d->p++;
            continue;
        }
        const size_t left = (size_t)(d->end - d->p);
        if (left >= 4 && !memcmp(d->p, "<!--", 4)) { subsonic_skip(d, "-->"); continue; }
        if (left >= 9 && !memcmp(d->p, "<![CDATA[", 9)) { subsonic_skip(d, "]]>"); continue; }
        if (left >= 2 && (d->p[1] == '?' || d->p[1] == '!')) { subsonic_skip(d, ">"); continue; }
        if (left >= 2 && d->p[1] == '/') {
            subsonic_skip(d, ">");
            if (d->depth > 0) d->depth--;
            continue;
        }
        const char *q = ++d->p;
        while (q < d->end && !subsonic_space(*q) && *q != '>' && *q != '/') q++;
        const subsonic_str_t name = { d->p, (size_t)(q - d->p) };
        const char *a = q;
        char quote = 0;                 /* a '>' may be in a value */
        for (; q < d->end && (quote || *q != '>'); q++) {
            if (quote) { if (*q == quote) quote = 0; }
            else if (*q == '"' || *q == '\'') quote = *q;
        }
        if (q >= d->end || !name.n) {   /* cut off in it */
            d->p = d->end;
            return false;
        }
        const bool alone = q > a && q[-1] == '/';
        d->name = name;
        d->attrs.s = a;
        d->attrs.n = (size_t)(q - a) - (alone ? 1 : 0);
        const int up = d->depth - 1;
        d->parent.s = up >= 0 && up < SUBSONIC_DEPTH ? d->open[up].s : "";
        d->parent.n = up >= 0 && up < SUBSONIC_DEPTH ? d->open[up].n : 0;
        if (!alone) {
            if (d->depth < SUBSONIC_DEPTH) d->open[d->depth] = name;
            d->depth++;
        }
        d->p = q + 1;
        return true;
    }
    return false;
}

static inline size_t subsonic_utf8(uint32_t c, char out[4])
{
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | c >> 12);
        out[1] = (char)(0x80 | (c >> 6 & 63));
        out[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (char)(0xF0 | c >> 18);
    out[1] = (char)(0x80 | (c >> 12 & 63));
    out[2] = (char)(0x80 | (c >> 6 & 63));
    out[3] = (char)(0x80 | (c & 63));
    return 4;
}

/* The character "&...;" at `s` stands for, and in *used how much of it
 * there was; 0 if it is none this knows. */
static inline uint32_t subsonic_entity(const char *s, size_t n, size_t *used)
{
    static const struct { const char *t; char c; } known[] = {
        { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' },
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        const size_t k = strlen(known[i].t);
        if (n >= k && !memcmp(s, known[i].t, k)) {
            *used = k;
            return (uint32_t)known[i].c;
        }
    }
    if (n < 4 || s[1] != '#') return 0;
    const bool hex = s[2] == 'x' || s[2] == 'X';
    uint32_t v = 0;
    for (size_t i = hex ? 3 : 2; i < n && i < 12; i++) {
        const char c = s[i];
        if (c == ';') {
            *used = i + 1;
            return v < 0x110000 && !(v >= 0xD800 && v < 0xE000) ? v : 0;
        }
        const int x = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (x < 0) return 0;
        v = v * (hex ? 16 : 10) + (uint32_t)x;
    }
    return 0;
}

/* An attribute of the tag it is at, its entities resolved, cut between two
 * letters if it is long; control characters are spaces. False, and "", if
 * it has none of that name. */
static inline bool subsonic_attr(const subsonic_doc_t *d, const char *name, char *out, size_t cap)
{
    if (!cap) return false;
    out[0] = '\0';
    const char *p = d->attrs.s, *const end = p + d->attrs.n;
    while (p < end) {
        while (p < end && subsonic_space(*p)) p++;
        const char *k = p;
        while (p < end && *p != '=' && !subsonic_space(*p)) p++;
        const subsonic_str_t key = { k, (size_t)(p - k) };
        while (p < end && *p != '"' && *p != '\'') p++;
        if (p >= end) return false;
        const char quote = *p++;
        const char *v = p;
        while (p < end && *p != quote) p++;
        const char *const stop = p++;
        if (!subsonic_is(key, name)) continue;
        size_t n = 0;
        while (v < stop) {
            char b[4];
            size_t used = 1, w;
            uint32_t c = *v == '&' ? subsonic_entity(v, (size_t)(stop - v), &used) : 0;
            const unsigned char u = (unsigned char)*v;
            if (c) {
                if (c < 0x20 || c == 0x7f) c = ' ';
                w = subsonic_utf8(c, b);
            } else if (u < 0x20 || u == 0x7f) {
                b[0] = ' ';
                w = used = 1;
            } else {
                w = u < 0xC0 ? 1 : u < 0xE0 ? 2 : u < 0xF0 ? 3 : 4;
                if (w > (size_t)(stop - v)) break;
                memcpy(b, v, w);
                used = w;
            }
            if (n + w >= cap) break;
            memcpy(out + n, b, w);
            n += w;
            v += used;
        }
        out[n] = '\0';
        return true;
    }
    return false;
}

/* A number of it; 0 if there is none, or it is none. */
static inline int subsonic_number(const subsonic_doc_t *d, const char *name)
{
    char b[12];
    int v = 0;
    if (!subsonic_attr(d, name, b, sizeof(b))) return 0;
    for (const char *p = b; *p; p++) {
        if (*p < '0' || *p > '9' || v > 99999999) return 0;
        v = v * 10 + (*p - '0');
    }
    return v;
}

typedef enum {
    SUBSONIC_OK,
    SUBSONIC_REFUSED,       /* the user, the password, or what the user may */
    SUBSONIC_GONE,          /* no such album or song now */
    SUBSONIC_FAILED,        /* another error of the server's */
    SUBSONIC_NOT_ONE,       /* no Subsonic server's answer: a web page */
} subsonic_reply_t;

/* Begins `d` on a body, and says what came. When it is SUBSONIC_OK the
 * next subsonic_next() is the first tag inside. */
static inline subsonic_reply_t subsonic_open(subsonic_doc_t *d, const char *body, size_t n)
{
    memset(d, 0, sizeof(*d));
    d->p = body;
    d->end = body + n;
    char status[8];
    if (!subsonic_next(d) || !subsonic_is(d->name, "subsonic-response")) return SUBSONIC_NOT_ONE;
    if (!subsonic_attr(d, "status", status, sizeof(status))) return SUBSONIC_NOT_ONE;
    if (!strcmp(status, "ok")) return SUBSONIC_OK;
    while (subsonic_next(d)) {
        if (!subsonic_is(d->name, "error")) continue;
        const int code = subsonic_number(d, "code");
        return (code >= 40 && code <= 44) || code == 50 ? SUBSONIC_REFUSED : code == 70 ? SUBSONIC_GONE : SUBSONIC_FAILED;
    }
    return SUBSONIC_FAILED;
}
