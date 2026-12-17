/*
 * vfs.h -- the Tab5's two volumes, "/sd" and "/usb", on Linux: the listener's
 * music folder, with ~/Podcasts in it as the Tab5's card has it, and the first
 * USB drive that is mounted. So its library and MPD server are built as they
 * are, and an index of a drive is good on either player.
 *
 * Included before everything else in those files, and gives each call that
 * takes a path the real one. A path that is under neither is left alone.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Any of them "": not there. */
void vfs_set_volumes(const char *music, const char *podcasts, const char *drive);
/* Into the caller's buffer, and false if it does not fit; the second, also
 * for a path that is on neither volume. */
bool vfs_to_real(const char *path, char *out, size_t size);
bool vfs_from_real(const char *path, char *out, size_t size);

FILE *vfs_fopen(const char *path, const char *mode);
DIR *vfs_opendir(const char *path);
struct dirent *vfs_readdir(DIR *d);
int vfs_stat(const char *path, struct stat *st);
int vfs_remove(const char *path);
int vfs_rename(const char *from, const char *to);
int vfs_mkdir(const char *path, mode_t mode);

#ifdef __cplusplus
}
#endif

#ifdef VFS_PATHS
#define fopen(p, m)  vfs_fopen(p, m)
#define opendir(p)   vfs_opendir(p)
#define readdir(d)   vfs_readdir(d)
#define stat(p, b)   vfs_stat(p, b)
#define remove(p)    vfs_remove(p)
#define rename(a, b) vfs_rename(a, b)
#define mkdir(p, m)  vfs_mkdir(p, m)
#endif
