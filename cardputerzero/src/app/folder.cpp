/* SPDX-License-Identifier: MIT */
#include "folder.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <mntent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cuedir.h"
#include "decoder.h"
#include "esp_log.h"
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
        if (folder) out.push_back({e->d_name, path, true, ""});
        else if (decoder_supports(e->d_name) && !cuedir_hides(cues, e->d_name)) out.push_back({e->d_name, path, false, ""});
    }
    closedir(d);
    for (int i = 0; i < cuedir_count(cues); i++) out.push_back({cuedir_label(cues, i), base + cuedir_name(cues, i), false, ""});
    cuedir_free(cues);
    /* By path, not by what is shown: the order it will play in. */
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        if (a.folder != b.folder) return a.folder;
        return strcasecmp(a.path.c_str(), b.path.c_str()) < 0;
    });
    return true;
}

/* USB disks with nothing of them mounted: plugged in a moment ago, or on a
 * system that leaves mounting to us. The kernel has them here before
 * anything has looked for a file system. */
static std::vector<Entry> waiting_drives(const std::vector<std::string>& mounted) {
    namespace fs = std::filesystem;
    const char* other = std::getenv("DEFEATIST_SYS_BLOCK");     /* for pictures */
    std::vector<Entry> v;
    std::error_code ec;
    const auto line = [](const fs::path& p) {
        std::ifstream f(p);
        std::string s;
        std::getline(f, s);
        const size_t end = s.find_last_not_of(" \n");
        return s.substr(0, end == std::string::npos ? 0 : end + 1);
    };
    for (auto i = fs::directory_iterator(other ? other : "/sys/block", ec); !ec && i != fs::directory_iterator(); i.increment(ec)) {
        const std::string disk = i->path().filename().string();
        std::error_code e;
        const fs::path real = fs::canonical(i->path(), e);
        if (e || disk.rfind("sd", 0) != 0 || real.string().find("/usb") == std::string::npos) continue;
        const std::string size = line(real / "size");
        if (size.empty() || size == "0") continue;              /* a reader with no card */
        if (std::any_of(mounted.begin(), mounted.end(), [&](const std::string& d) { return d.rfind("/dev/" + disk, 0) == 0; })) continue;
        const std::string vendor = line(real / "device/vendor"), model = line(real / "device/model");
        const std::string name = vendor.empty() || model.empty() ? vendor + model : vendor + " " + model;
        v.push_back({name.empty() ? disk : name, "", true, disk});
    }
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.device < b.device; });
    return v;
}

std::vector<Entry> places() {
    std::vector<Entry> v;
    std::vector<std::string> mounted;
    if (const char* h = std::getenv("HOME"); h && *h == '/') {
        const std::string home = h;
        if (is_folder(home + "/Music")) v.push_back({"Music", home + "/Music", true, ""});
        v.push_back({"Home", home, true, ""});
    }
    if (FILE* f = setmntent("/proc/self/mounts", "r")) {
        while (const mntent* m = getmntent(f)) {        /* which undoes \040 */
            const std::string at = m->mnt_dir;
            mounted.push_back(m->mnt_fsname);
            for (const char* under : {"/media/", "/run/media/", "/mnt/"}) {
                if (at.rfind(under, 0) == 0) v.push_back({at.substr(at.rfind('/') + 1), at, true, ""});
            }
        }
        endmntent(f);
    }
    for (auto& d : waiting_drives(mounted)) v.push_back(std::move(d));
    return v;
}

std::vector<Entry> drives() {
    std::vector<Entry> v;
    for (auto& e : places()) {
        for (const char* under : {"/media/", "/run/media/", "/mnt/"}) if (e.device.empty() && e.path.rfind(under, 0) == 0) {
            v.push_back(std::move(e));
            break;
        }
    }
    return v;
}

std::string mount_drive(const std::string& disk) {
    /* Into a command line: a disk's name is sd and letters. */
    if (disk.size() < 3 || disk.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos) return "";
    /* Its partitions, or itself if it has none. udisks says where:
     * "Mounted /dev/sda1 at /media/pi/MUSIC". */
    const std::string command = "for p in /dev/" + disk + "[0-9]* /dev/" + disk + "; do [ -b \"$p\" ] && "
        "timeout 30 udisksctl mount --no-user-interaction -b \"$p\" && break; done 2>&1";
    FILE* f = popen(command.c_str(), "r");
    if (!f) return "";
    char b[512];
    while (std::fgets(b, sizeof b, f)) ESP_LOGI("drive", "%.*s", static_cast<int>(std::strcspn(b, "\n")), b);
    pclose(f);
    std::string at;
    if (FILE* m = setmntent("/proc/self/mounts", "r")) {
        while (const mntent* e = getmntent(m)) {
            if (at.empty() && std::string(e->mnt_fsname).rfind("/dev/" + disk, 0) == 0) at = e->mnt_dir;
        }
        endmntent(m);
    }
    return at;
}

bool is_place(const std::string& dir) {
    if (dir == "/") return true;
    const auto all = places();
    /* Music is in Home, and up from it is the places, not Home. */
    return std::any_of(all.begin(), all.end(), [&](const Entry& e) { return e.device.empty() && e.path == dir; });
}

} // namespace app
