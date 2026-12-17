/*
 * mediadir_linux.c -- mediadir.h over POSIX: a file's date as the Tab5 has it
 * from a FAT drive, to its two seconds, so that the same drive's index holds
 * for both.
 *
 * SPDX-License-Identifier: MIT
 */
#include "mediadir.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fat_date.h"

/* Whether a link leads back to a folder that it is in. */
static bool leads_back(const char *link)
{
    char to[PATH_MAX], at[PATH_MAX];
    if (!realpath(link, to)) return false;
    snprintf(at, sizeof at, "%s", link);
    *strrchr(at, '/') = '\0';
    char real[PATH_MAX];
    const size_t n = strlen(to);
    return realpath(at, real) && strncmp(real, to, n) == 0 && (real[n] == '/' || !real[n] || n == 1);
}

static DIR *s_d;
static char s_dir[512 + 8];

bool mdir_open(const char *path)
{
    if (strlen(path) >= sizeof s_dir) return false;
    strcpy(s_dir, path);
    s_d = opendir(path);
    /* A folder that is another's is empty here, not the end of the library:
     * ~/Music may have one. */
    return s_d || errno == EACCES;
}

int mdir_next(mdir_ent_t *out)
{
    static char name[sizeof(((struct dirent *)0)->d_name)];
    while (s_d) {
        errno = 0;
        const struct dirent *e = readdir(s_d);
        if (!e) return errno ? -1 : 0;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char at[sizeof s_dir + sizeof name + 1], real[4096];
        struct stat st;
        snprintf(name, sizeof name, "%s", e->d_name);
        snprintf(at, sizeof at, "%s/%s", s_dir, name);
        if (!vfs_to_real(at, real, sizeof real) || fat_date_stat(real, &st) != 0) {
            if (errno == ENOENT || errno == ELOOP || errno == EACCES) continue;     /* a link to nothing */
            return -1;
        }
        const bool folder = S_ISDIR(st.st_mode);
        if (folder && e->d_type != DT_DIR && leads_back(real)) continue;
        struct tm t;
        const time_t when = st.st_mtime;
        gmtime_r(&when, &t);
        const int y = t.tm_year < 80 ? 0 : t.tm_year > 207 ? 127 : t.tm_year - 80;
        out->name = name;
        out->is_dir = folder;
        out->stamp.mtime = midx_fat_time((uint16_t)(y << 9 | (t.tm_mon + 1) << 5 | t.tm_mday),
                                         (uint16_t)(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2));
        out->stamp.size = out->is_dir ? 0 : (uint64_t)st.st_size;
        return 1;
    }
    return 0;
}

void mdir_close(void)
{
    if (s_d) closedir(s_d);
    s_d = NULL;
}
