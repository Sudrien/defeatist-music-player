/* SPDX-License-Identifier: MIT */
#include "fat_date.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/vfs.h>
#include <unistd.h>

#define FAT_MAGIC 0x4d44        /* linux/magic.h MSDOS_SUPER_MAGIC */

/* linux/fs/fat/misc.c fat_tz_offset(), and inode.c for how it is said. */
long fat_date_added(const char *options, int minutes_west)
{
    for (const char *o = options; o && *o; o = strchr(o, ',') ? strchr(o, ',') + 1 : NULL) {
        if (strncmp(o, "tz=UTC", 6) == 0) return 0;
        if (strncmp(o, "time_offset=", 12) == 0) return -60L * atoi(o + 12);
    }
    return 60L * minutes_west;
}

/* The options of the mount a device is, after the " - " and two words. */
static void options_of(dev_t dev, char *out, size_t size)
{
    out[0] = '\0';
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f) return;
    char *line = NULL;
    size_t room = 0;
    while (getline(&line, &room, f) > 0) {
        unsigned ma, mi;
        if (sscanf(line, "%*d %*d %u:%u", &ma, &mi) != 2 || makedev(ma, mi) != dev) continue;
        const char *p = strstr(line, " - ");
        for (int i = 0; p && i < 3; i++) p = strchr(p + 1, ' ');
        if (p) snprintf(out, size, "%.*s", (int)strcspn(p + 1, "\n"), p + 1);
        break;
    }
    free(line);
    fclose(f);
}

int fat_date_stat(const char *path, struct stat *st)
{
    if (stat(path, st) != 0) return -1;
    struct statfs fs;
    if (statfs(path, &fs) != 0 || fs.f_type != FAT_MAGIC) return 0;
    /* glibc's gettimeofday() no longer passes the zone on. */
    struct timeval tv;
    struct timezone tz = {0};
#ifdef SYS_gettimeofday
    if (syscall(SYS_gettimeofday, &tv, &tz) != 0) tz.tz_minuteswest = 0;
#endif
    char options[512];
    options_of(st->st_dev, options, sizeof options);
    st->st_mtim.tv_sec -= fat_date_added(options, tz.tz_minuteswest);
    return 0;
}
