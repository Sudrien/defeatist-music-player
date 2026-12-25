/* SPDX-License-Identifier: MIT */
#include "on_disk.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

bool file_on_disk(FILE *f, const char *path)
{
    if (fflush(f) != 0) return false;
    /* Some shares cannot, and are not to be refused for it. */
    if (fsync(fileno(f)) != 0 && errno != EINVAL && errno != ENOTSUP && errno != ENOSYS) return false;

    char dir[600];
    const char *end = strrchr(path, '/');
    if (!end || (size_t)snprintf(dir, sizeof(dir), "%.*s/", (int)(end - path), path) >= sizeof(dir)) return true;
    const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
    return true;
}
