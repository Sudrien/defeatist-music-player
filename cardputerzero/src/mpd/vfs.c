/* SPDX-License-Identifier: MIT */
#include "vfs.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>

#include "storage.h"

#define ROOM 4096

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static char s_music[ROOM], s_podcasts[ROOM], s_drive[ROOM];
static uint32_t s_generation;

/* The card's folder of podcasts, for the one listing that it is missing from. */
static _Thread_local DIR *t_card;
static _Thread_local struct dirent t_podcasts;

void vfs_set_volumes(const char *music, const char *podcasts, const char *drive)
{
    char own[ROOM + 16];
    struct stat st;
    snprintf(own, sizeof own, "%s/Podcasts", music);
    if (stat(own, &st) == 0) podcasts = "";         /* the music folder has its own */
    pthread_mutex_lock(&s_mu);
    if (strcmp(s_music, music) || strcmp(s_podcasts, podcasts) || strcmp(s_drive, drive)) {
        snprintf(s_music, sizeof s_music, "%s", music);
        snprintf(s_podcasts, sizeof s_podcasts, "%s", podcasts);
        snprintf(s_drive, sizeof s_drive, "%s", drive);
        s_generation++;
    }
    pthread_mutex_unlock(&s_mu);
}

/* What is after `dir` in `path`, or NULL. */
static const char *below(const char *path, const char *dir)
{
    const size_t n = strlen(dir);
    return n && strncmp(path, dir, n) == 0 && (path[n] == '/' || !path[n]) ? path + n : NULL;
}

static bool join(char *out, size_t size, const char *a, const char *b)
{
    const int n = snprintf(out, size, "%s%s", a, b);
    return n >= 0 && (size_t)n < size;
}

bool vfs_to_real(const char *path, char *out, size_t size)
{
    const char *r;
    bool ok;
    pthread_mutex_lock(&s_mu);
    if (s_podcasts[0] && (r = below(path, STORAGE_SD_MOUNT "/Podcasts"))) ok = join(out, size, s_podcasts, r);
    else if (s_music[0] && (r = below(path, STORAGE_SD_MOUNT))) ok = join(out, size, s_music, r);
    else if (s_drive[0] && (r = below(path, STORAGE_USB_MOUNT))) ok = join(out, size, s_drive, r);
    else ok = join(out, size, path, "");
    pthread_mutex_unlock(&s_mu);
    return ok;
}

bool vfs_from_real(const char *path, char *out, size_t size)
{
    const char *r;
    bool ok = false;
    pthread_mutex_lock(&s_mu);
    if ((r = below(path, s_podcasts))) ok = join(out, size, STORAGE_SD_MOUNT "/Podcasts", r);
    else if ((r = below(path, s_drive))) ok = join(out, size, STORAGE_USB_MOUNT, r);
    else if ((r = below(path, s_music))) ok = join(out, size, STORAGE_SD_MOUNT, r);
    pthread_mutex_unlock(&s_mu);
    return ok;
}

#define REAL(p, name, failed) \
    char name[ROOM]; \
    if (!vfs_to_real(p, name, sizeof name)) { errno = ENAMETOOLONG; return failed; }

FILE *vfs_fopen(const char *path, const char *mode) { REAL(path, r, NULL) return fopen(r, mode); }
int vfs_stat(const char *path, struct stat *st) { REAL(path, r, -1) return stat(r, st); }
int vfs_remove(const char *path) { REAL(path, r, -1) return remove(r); }
int vfs_mkdir(const char *path, mode_t mode) { REAL(path, r, -1) return mkdir(r, mode); }
int vfs_rename(const char *from, const char *to)
{
    REAL(from, a, -1)
    REAL(to, b, -1)
    return rename(a, b);
}

DIR *vfs_opendir(const char *path)
{
    REAL(path, r, NULL)
    DIR *d = opendir(r);
    if (strcmp(path, STORAGE_SD_MOUNT) == 0) {
        pthread_mutex_lock(&s_mu);
        t_card = s_podcasts[0] ? d : NULL;
        pthread_mutex_unlock(&s_mu);
    } else if (t_card == d) {
        t_card = NULL;          /* that one was closed */
    }
    return d;
}

struct dirent *vfs_readdir(DIR *d)
{
    errno = 0;
    struct dirent *e = readdir(d);
    if (e || errno || !d || t_card != d) return e;
    t_card = NULL;
    t_podcasts.d_type = DT_DIR;
    strcpy(t_podcasts.d_name, "Podcasts");
    return &t_podcasts;
}

/* --- feckless_storage_handler's, of these two ------------------------------ */

bool storage_present(storage_id_t id)
{
    pthread_mutex_lock(&s_mu);
    const bool is = id == STORAGE_SD ? s_music[0] : id == STORAGE_USB && s_drive[0];
    pthread_mutex_unlock(&s_mu);
    return is;
}
const char *storage_mount_path(storage_id_t id) { return id == STORAGE_USB ? STORAGE_USB_MOUNT : STORAGE_SD_MOUNT; }
const char *storage_label(storage_id_t id) { return id == STORAGE_USB ? "USB" : "Music"; }
uint32_t storage_generation(void)
{
    pthread_mutex_lock(&s_mu);
    const uint32_t g = s_generation;
    pthread_mutex_unlock(&s_mu);
    return g;
}
/* Linux keeps a drive that has a file open. */
void storage_hold_background(storage_id_t id) { (void)id; }
void storage_hold_readers(uint32_t mask) { (void)mask; }
void storage_hold_brief(storage_id_t id) { (void)id; }
void storage_release_brief(storage_id_t id) { (void)id; }
