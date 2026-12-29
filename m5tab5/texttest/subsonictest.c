/*
 * subsonictest.c -- subsonic.h: the token, the addresses and the answers,
 * which are Navidrome 0.58.5's own with their longer attributes cut out;
 * and every one of them cut off at each byte.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "subsonic.h"

static int checks, failures;

#define CHECK(cond, ...) do {                                           \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        printf("  FAIL (%s:%d): ", __FILE__, __LINE__);                 \
        printf(__VA_ARGS__);                                            \
        printf("\n");                                                   \
        failures++;                                                     \
    }                                                                   \
} while (0)

#define HEAD "<subsonic-response xmlns=\"http://subsonic.org/restapi\" status=\"ok\" version=\"1.16.1\" type=\"navidrome\">"
#define TAIL "</subsonic-response>"

static const char ARTISTS[] = HEAD
    "<artists lastModified=\"1798571764000\" ignoredArticles=\"The El La\"><index name=\"#\">"
    "<artist id=\"2t8s\" name=\"...And Dots\" albumCount=\"1\"><roles>artist</roles><roles>maincredit</roles></artist></index>"
    "<index name=\"B\"><artist id=\"5D0g\" name=\"Bj\xC3\xB6rk &amp; Co\" albumCount=\"12\" sortName=\"bjork &amp; co\"></artist>"
    "</index></artists>" TAIL;
static const char ALBUM[] = HEAD
    "<album id=\"2taQ\" name=\"Stairs &lt;Landings&gt;\" artist=\"Bj\xC3\xB6rk\" songCount=\"2\" year=\"2001\">"
    "<discTitles disc=\"1\" title=\"\"></discTitles><artists id=\"3l4M\" name=\"Bj\xC3\xB6rk\"></artists>"
    "<song id=\"HXKV\" parent=\"2taQ\" isDir=\"false\" title=\"One: &#34;why?&#34;\" track=\"1\" suffix=\"flac\" duration=\"8\" discNumber=\"1\">"
    "<artists id=\"3l4M\" name=\"Bj\xC3\xB6rk\"></artists></song>"
    "<song id='B3Dl' title='a > b' track='10' suffix='opus'/></album>" TAIL;
static const char REFUSED[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<subsonic-response status=\"failed\" version=\"1.16.1\">"
    "<error code=\"40\" message=\"Wrong username or password\"></error>" TAIL;

static void hex(const char *a, const char *b, const char *want)
{
    char h[SUBSONIC_HEX];
    subsonic_md5(a, b, h);
    CHECK(!strcmp(h, want), "md5(\"%s\"\"%s\"): %s", a, b, h);
}

static void base(const char *typed, const char *want)
{
    char b[64];
    const bool ok = subsonic_base(typed, b, sizeof(b));
    CHECK(want ? ok && !strcmp(b, want) : !ok && !b[0], "\"%s\": %d \"%s\"", typed, ok, b);
}

/* Every byte of it on the heap, for ASan, and all that can be asked. */
static int walk(const char *body, size_t n)
{
    char *m = malloc(n ? n : 1);
    if (!m) exit(1);
    memcpy(m, body, n);
    subsonic_doc_t d;
    int tags = 0;
    if (subsonic_open(&d, m, n) == SUBSONIC_OK) {
        char b[8];
        while (subsonic_next(&d)) {
            tags++;
            (void)subsonic_attr(&d, "title", b, sizeof(b));
            (void)subsonic_attr(&d, "nothing", b, sizeof(b));
            (void)subsonic_number(&d, "track");
        }
    }
    free(m);
    return tags;
}

int main(void)
{
    printf("subsonictest\n");

    printf("  the token\n");
    hex("", "", "d41d8cd98f00b204e9800998ecf8427e");
    hex("message ", "digest", "f96b697d7cb7938d525a2f31aaf161d0");
    hex("abcdefghijklmnopqrstuvwxyz", "", "c3fcd3d76192e4007dfb496cca67e13b");
    /* 62 and 80 bytes: the length in a block of its own, and two blocks. */
    hex("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz0123456789", "d174ab98d277d9f5a5611c2c9f419d9f");
    hex("1234567890123456789012345678901234567890", "1234567890123456789012345678901234567890", "57edf4a22be3c955ac49da2e2107b67a");
    hex("sesame", "c19b2d", "26719a1196d2a940705a59634eb18eab");       /* the API's own example */

    printf("  the server's address\n");
    base("192.168.1.5:4533/", "http://192.168.1.5:4533");
    base("10.0.0.2", "http://10.0.0.2");
    base("172.32.0.1", "https://172.32.0.1");
    base("nas:4533", "http://nas:4533");
    base("nas.local/music/", "http://nas.local/music");
    base("music.example.org", "https://music.example.org");
    base("10.example.org", "https://10.example.org");
    base("http://music.example.org/rest", "http://music.example.org");
    base("https://192.168.1.5", "https://192.168.1.5");
    base("", NULL);
    base("http://", NULL);
    base("ftp://nas", NULL);
    base("me:secret@nas", NULL);
    base("nas/?u=x", NULL);
    base("n as", NULL);
    base("a-name-that-is-longer-than-there-is-room-for-in-this-test.example.org", NULL);

    printf("  a request\n");
    {
        char u[256];
        CHECK(subsonic_url(u, sizeof(u), "http://nas", "J\xC3\xB6 & co", "TT", "SS", "search3", "query", "a b+c", "&songCount=0"), "it fits");
        CHECK(!strcmp(u, "http://nas/rest/search3.view?v=1.13.0&c=Defeatist&t=TT&s=SS&u=J%C3%B6%20%26%20co&query=a%20b%2Bc&songCount=0"), "%s", u);
        CHECK(subsonic_shown(u) == 28 && !strncmp(u, "http://nas/rest/search3.view", 28) && u[28] == '?', "shown: %d", subsonic_shown(u));
        const size_t whole = strlen(u);
        int fits = 0;
        for (size_t cap = 0; cap <= whole + 1; cap++) {
            char *m = malloc(cap + 1);
            if (!m) return 1;
            if (subsonic_url(m, cap, "http://nas", "J\xC3\xB6 & co", "TT", "SS", "search3", "query", "a b+c", "&songCount=0")) fits++;
            free(m);
        }
        CHECK(fits == 1, "it fits in less than it is: %d", fits);
        CHECK(subsonic_url(u, sizeof(u), "http://nas", "a", "T", "S", "ping", NULL, NULL, "") && !strcmp(u + strlen(u) - 4, "&u=a"), "%s", u);
    }

    printf("  answers\n");
    {
        subsonic_doc_t d;
        char b[64];
        int n = 0;
        CHECK(subsonic_open(&d, ARTISTS, sizeof(ARTISTS) - 1) == SUBSONIC_OK, "artists");
        while (subsonic_next(&d)) {
            if (!subsonic_is(d.name, "artist") || !subsonic_is(d.parent, "index")) continue;
            (void)subsonic_attr(&d, "name", b, sizeof(b));
            CHECK(!strcmp(b, n ? "Bj\xC3\xB6rk & Co" : "...And Dots"), "artist %d: %s", n, b);
            n++;
        }
        CHECK(n == 2 && d.depth == 0, "%d artists, %d open", n, d.depth);

        CHECK(subsonic_open(&d, ALBUM, sizeof(ALBUM) - 1) == SUBSONIC_OK && subsonic_next(&d) && subsonic_is(d.name, "album"), "album");
        CHECK(subsonic_attr(&d, "name", b, sizeof(b)) && !strcmp(b, "Stairs <Landings>"), "%s", b);
        CHECK(subsonic_number(&d, "year") == 2001 && !subsonic_number(&d, "name") && !subsonic_number(&d, "none"), "numbers");
        CHECK(subsonic_attr(&d, "artist", b, 4) && !strcmp(b, "Bj"), "a letter was split: %s", b);
        for (n = 0; subsonic_next(&d);) {
            if (!subsonic_is(d.name, "song") || !subsonic_is(d.parent, "album")) continue;
            (void)subsonic_attr(&d, "title", b, sizeof(b));
            CHECK(!strcmp(b, n ? "a > b" : "One: \"why?\""), "song %d: %s", n, b);
            CHECK(subsonic_number(&d, "track") == (n ? 10 : 1), "song %d: track", n);
            CHECK(subsonic_attr(&d, "id", b, sizeof(b)) && !strcmp(b, n ? "B3Dl" : "HXKV"), "song %d: id %s", n, b);
            n++;
        }
        CHECK(n == 2, "%d songs", n);

        const struct { const char *s; subsonic_reply_t want; } r[] = {
            { REFUSED, SUBSONIC_REFUSED },
            { "<subsonic-response status=\"failed\"><error code=\"70\"/>" TAIL, SUBSONIC_GONE },
            { "<subsonic-response status=\"failed\"><error code=\"0\"/>" TAIL, SUBSONIC_FAILED },
            { "<subsonic-response status=\"failed\"/>", SUBSONIC_FAILED },
            { "<!DOCTYPE html><html><title>No</title></html>", SUBSONIC_NOT_ONE },
            { "{\"subsonic-response\":{\"status\":\"ok\"}}", SUBSONIC_NOT_ONE },
            { "", SUBSONIC_NOT_ONE },
        };
        for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) {
            const subsonic_reply_t got = subsonic_open(&d, r[i].s, strlen(r[i].s));
            CHECK(got == r[i].want, "answer %zu: %d", i, (int)got);
        }
    }

    printf("  odd ones\n");
    {
        subsonic_doc_t d;
        char b[32];
        const char x[] = HEAD "<!-- <song title=\"no\"/> --><![CDATA[<song title=\"no\">]]>"
                         "<s t=\"&#x5C71;&#0;&#xD800;&bad;&\" u=\"a&#10;b\tc\"/>" TAIL;
        CHECK(subsonic_open(&d, x, sizeof(x) - 1) == SUBSONIC_OK && subsonic_next(&d) && subsonic_is(d.name, "s"), "a comment was read");
        CHECK(subsonic_attr(&d, "t", b, sizeof(b)) && !strcmp(b, "\xE5\xB1\xB1&#0;&#xD800;&bad;&"), "entities: %s", b);
        CHECK(subsonic_attr(&d, "u", b, sizeof(b)) && !strcmp(b, "a b c"), "control characters: %s", b);
        char deep[SUBSONIC_DEPTH * 8 + sizeof(HEAD)] = HEAD;
        for (int i = 0; i < 2 * SUBSONIC_DEPTH; i++) strcat(deep, "<a>");
        CHECK(walk(deep, strlen(deep)) == 2 * SUBSONIC_DEPTH, "deep");
    }

    printf("  cut off anywhere\n");
    {
        const struct { const char *s; size_t n; } all[] = {
            { ARTISTS, sizeof(ARTISTS) - 1 }, { ALBUM, sizeof(ALBUM) - 1 }, { REFUSED, sizeof(REFUSED) - 1 },
        };
        for (size_t i = 0; i < 3; i++) {
            int last = 0;
            for (size_t n = 0; n <= all[i].n; n++) {
                const int t = walk(all[i].s, n);
                CHECK(t >= last, "%zu, cut at %zu", i, n);
                last = t;
            }
        }
    }

    printf("subsonictest: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
