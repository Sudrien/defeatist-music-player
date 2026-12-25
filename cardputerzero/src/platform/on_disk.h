/*
 * on_disk.h -- 10023: a file that is on the disk and not only in Linux's
 * memory, for replaygain.c, whose backup has to be before what it is for.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What was written to `f`, open as `path`, and its name in its folder. */
bool file_on_disk(FILE *f, const char *path);

#ifdef __cplusplus
}
#endif
