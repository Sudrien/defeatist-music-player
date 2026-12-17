/*
 * storage_linux.c -- feckless_storage_handler's calls, for the decoder's
 * files, on Linux.
 *
 * storage_io.c there is an arbiter: one lease at a time on one SD bus, so
 * a scan cannot starve the decoder. Linux schedules its own I/O, and its
 * page cache stands in front of it, so the calls are plain stdio here and
 * nobody is asked to yield.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <strings.h>

#include "poddl.h"
#include "storage.h"
#include "storage_io.h"
#include "vfs.h"

FILE *storage_io_open(const char *path, const char *mode) { return vfs_fopen(path, mode); }
int   storage_io_close(FILE *f) { return fclose(f); }
void  storage_io_acquire(storage_io_class_t cls) { (void)cls; }
void  storage_io_release(void) { }
bool  storage_io_should_yield(storage_io_class_t cls) { (void)cls; return false; }

size_t storage_io_fread(void *dst, size_t len, FILE *f, storage_io_class_t cls)
{
    (void)cls;
    return fread(dst, 1, len, f);
}

bool storage_io_read_at(FILE *f, int64_t off, void *dst, size_t len, storage_io_class_t cls)
{
    (void)cls;
    return fseeko(f, (off_t)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
}

/* storage.c's two that are only about names, as they are there. */
bool storage_join_path(char *out, size_t out_len, const char *dir, const char *name)
{
    if (!out || out_len == 0) return false;
    out[0] = '\0';
    if (!dir || !name) return false;

    const size_t dn = strlen(dir);
    const size_t nn = strlen(name);
    const size_t sep = (dn && dir[dn - 1] == '/') ? 0 : 1;
    if (dn + sep + nn + 1 > out_len) return false;

    memcpy(out, dir, dn);
    if (sep) out[dn] = '/';
    memcpy(out + dn + sep, name, nn + 1);
    return true;
}

bool storage_is_hidden(const char *name)
{
    return !name || name[0] == '.' ||
           strcasecmp(name, "System Volume Information") == 0 ||
           strcasecmp(name, "$RECYCLE.BIN") == 0;
}

/* FAT's hidden flag, for other systems' file managers: on Linux the dot is
 * enough. */
void storage_mark_hidden(const char *path) { (void)path; }

/* No podcast downloads yet, so no file is one still arriving. */
bool poddl_live(const char *path, char *part, size_t part_size,
                int64_t *ready, int64_t *total, poddl_state_t *st)
{
    (void)path; (void)part; (void)part_size; (void)ready; (void)total; (void)st;
    return false;
}
