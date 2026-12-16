/*
 * fat_date.h -- a file's date as the Tab5 reads it, for replaygain.c, which
 * believes a sidecar by it.
 *
 * FAT keeps the hands of a clock and not whose. The Tab5 has no time zone
 * and takes them for UTC; Linux takes them for the kernel's zone, unless
 * the mount says otherwise, and that is the board's own once something has
 * told the kernel. So the same file is hours apart on the two, and what
 * Linux added is taken off again here.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

int fat_date_stat(const char *path, struct stat *st);

/* Seconds Linux adds: from a vfat mount's options, as /proc/self/mountinfo
 * has them, and the kernel's minutes west of Greenwich. */
long fat_date_added(const char *options, int minutes_west);

#ifdef __cplusplus
}
#endif
