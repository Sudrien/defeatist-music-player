/* SPDX-License-Identifier: MIT */
#include "folder.h"

#include <algorithm>
#include <cstdlib>
#include <dirent.h>
#include <mntent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cuedir.h"
#include "decoder.h"
#include "storage.h"

namespace app {
namespace {

bool is_folder(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

} // namespace

bool read_folder(const std::string& dir, std::vector<Entry>& out) {
    out.clear();
    DIR* d = opendir(dir.c_str());
    if (!d) return false;
    const std::string base = dir == "/" ? dir : dir + "/";
    cuedir_t* cues = cuedir_load(dir.c_str(), STORAGE_IO_BACKGROUND);
    while (const dirent* e = readdir(d)) {
        if (storage_is_hidden(e->d_name)) continue;
        const std::string path = base + e->d_name;
        /* A link to a folder is a folder; some file systems say neither. */
        const bool folder = e->d_type == DT_DIR || ((e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) && is_folder(path));
        if (folder) out.push_back({e->d_name, path, true});
        else if (decoder_supports(e->d_name) && !cuedir_hides(cues, e->d_name)) out.push_back({e->d_name, path, false});
    }
    closedir(d);
    for (int i = 0; i < cuedir_count(cues); i++) out.push_back({cuedir_label(cues, i), base + cuedir_name(cues, i), false});
    cuedir_free(cues);
    /* By path, not by what is shown: the order it will play in. */
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        if (a.folder != b.folder) return a.folder;
        return strcasecmp(a.path.c_str(), b.path.c_str()) < 0;
    });
    return true;
}

std::vector<Entry> places() {
    std::vector<Entry> v;
    if (const char* h = std::getenv("HOME"); h && *h == '/') {
        const std::string home = h;
        if (is_folder(home + "/Music")) v.push_back({"Music", home + "/Music", true});
        v.push_back({"Home", home, true});
    }
    if (FILE* f = setmntent("/proc/self/mounts", "r")) {
        while (const mntent* m = getmntent(f)) {        /* which undoes \040 */
            const std::string at = m->mnt_dir;
            for (const char* under : {"/media/", "/run/media/", "/mnt/"}) {
                if (at.rfind(under, 0) == 0) v.push_back({at.substr(at.rfind('/') + 1), at, true});
            }
        }
        endmntent(f);
    }
    return v;
}

bool is_place(const std::string& dir) {
    if (dir == "/") return true;
    const auto all = places();
    /* Music is in Home, and up from it is the places, not Home. */
    return std::any_of(all.begin(), all.end(), [&](const Entry& e) { return e.path == dir; });
}

} // namespace app
