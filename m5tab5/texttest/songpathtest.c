/*
 * songpathtest.c -- songpath.h (10031): a music server's names made into
 * folders and files, the CardputerZero's music_check's cases among them.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "songpath.h"

static int checks, failures;

static void is(const char *what, const char *got, const char *want)
{
    checks++;
    if (!strcmp(got, want)) return;
    failures++;
    printf("  FAIL %s: \"%s\", not \"%s\"\n", what, got, want);
}

static void file(int disc, int track, const char *title, bool discs, const char *want)
{
    char f[SONGPATH_FILE_MAX];
    songpath_file(disc, track, title, discs, f);
    is("file", f, want);
}

static void ext(const char *suffix, const char *want)
{
    char e[SONGPATH_EXT_MAX];
    songpath_ext(suffix, e);
    is("extension", e, want);
}

int main(void)
{
    char a[SONGPATH_ALBUM_MAX], f[SONGPATH_FILE_MAX], p[SONGPATH_MAX], longest[600];
    printf("songpathtest\n");

    songpath_album("...And Dots", "../../etc", a);
    is("album", a, "_..And Dots/_._.._etc");
    songpath_album("", "", a);
    is("nothing said", a, "_/_");
    songpath_album("AC/DC", "Who Made Who?", a);
    is("album", a, "AC_DC/Who Made Who_");

    file(1, 1, "One: \"why?\"", false, "01 One_ _why__");
    file(2, 1, "A", true, "2-01 A");
    file(0, 12, "A", true, "1-12 A");
    file(2, 0, "Z", true, "Z");
    file(1, 100, "A", false, "100 A");
    file(0, 0, ".hidden", false, "_hidden");

    ext("FLAC", "flac");
    ext("mp3", "mp3");
    ext("../sh", "");
    ext("toolong", "");
    ext("", "");

    /* The longest of each, and the second of one name, still fit. */
    memset(longest, 'x', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    songpath_album(longest, longest, a);
    songpath_file(10, 100, longest, true, f);
    songpath_again(f, 2);
    checks++;
    if (strcmp(f + strlen(f) - 4, " (2)")) { failures++; printf("  FAIL the second: %s\n", f); }
    checks++;
    if (!songpath_full("/sdcard", a, f, "flac", p) || strncmp(p, "/sdcard/Music/xxx", 17) || strcmp(p + strlen(p) - 9, " (2).flac")) {
        failures++;
        printf("  FAIL the longest: %s\n", p);
    }
    longest[SONGPATH_MOUNT_MAX * 2] = '\0';
    checks++;
    if (songpath_full(longest, a, f, "flac", p)) { failures++; printf("  FAIL one that does not fit\n"); }

    printf("songpathtest: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
