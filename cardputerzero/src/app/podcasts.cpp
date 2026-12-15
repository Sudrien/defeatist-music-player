/* SPDX-License-Identifier: MIT */
#include "podcasts.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <strings.h>
#include <unistd.h>

#include "podparse.h"
#include "settings.h"

namespace app {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxPositions = 500;
/* src: chosen. This near its end an episode is over, and starts anew; this
 * near its start, what is known of it is left as it was. */
constexpr uint32_t kEdgeSec = 20;

std::string env_folder(const char* name, const char* under_home) {
    const char* x = std::getenv(name);
    if (x && *x == '/') return x;
    const char* h = std::getenv("HOME");
    return std::string(h && *h == '/' ? h : "/tmp") + under_home;
}

/* Beside it and moved over; its folder is made. */
bool write_file(const std::string& at, const std::string& text, mode_t mode) {
    std::error_code ec;
    fs::create_directories(fs::path(at).parent_path(), ec);
    const std::string tmp = at + ".new";
    std::remove(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) return false;
    bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok && std::rename(tmp.c_str(), at.c_str()) == 0) return true;
    std::remove(tmp.c_str());
    return false;
}

std::string read_file(const std::string& at) {
    std::ifstream f(at, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

std::string positions_path() { return env_folder("XDG_STATE_HOME", "/.local/state") + "/defeatist/positions"; }
std::string key_path() { return fs::path(Settings::path()).parent_path().string() + "/podcastindex"; }

} // namespace

std::string podcasts_root() {
    const char* h = std::getenv("HOME");
    return std::string(h && *h == '/' ? h : "/tmp") + "/Podcasts";
}

std::string show_folder(const Show& s) {
    char name[PODPARSE_NAME];
    podparse_folder(s.title.c_str(), name);
    return podcasts_root() + "/" + name;
}

std::vector<Show> read_shows() {
    std::vector<Show> v;
    std::error_code ec;
    for (auto i = fs::directory_iterator(podcasts_root(), ec); !ec && i != fs::directory_iterator(); i.increment(ec)) {
        const std::string text = read_file(i->path().string() + "/.podcast");
        char url[512], title[256];
        Show s;
        if (!podparse_link_read(text.data(), text.size(), &s.id, url, sizeof url, title, sizeof title)) continue;
        if (!s.id) s.url = url;
        s.title = title[0] ? title : i->path().filename().string();
        v.push_back(s);
    }
    std::sort(v.begin(), v.end(), [](const Show& a, const Show& b) { return strcasecmp(a.title.c_str(), b.title.c_str()) < 0; });
    return v;
}

bool keep_show(const Show& s) {
    char link[1024];
    return podparse_link_write(s.id, s.url.c_str(), s.title.c_str(), link, sizeof link) &&
           write_file(show_folder(s) + "/.podcast", link, 0644);
}

bool drop_show(const Show& s) {
    const std::string dir = show_folder(s);
    if (std::remove((dir + "/.podcast").c_str()) != 0) return false;
    rmdir(dir.c_str());         /* which fails if anything is in it */
    return true;
}

std::map<std::string, std::string> read_episodes(const Show& s) {
    std::map<std::string, std::string> v;
    const std::string dir = show_folder(s);
    DIR* d = opendir(dir.c_str());
    if (!d) return v;
    while (const dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        const size_t dot = n.rfind('.');
        if (n[0] == '.' || dot == std::string::npos || !podparse_ext_ok(n.c_str() + dot + 1)) continue;
        v[n.substr(0, dot)] = dir + "/" + n;
    }
    closedir(d);
    return v;
}

Positions::Positions() {
    std::ifstream f(positions_path());
    for (std::string line; std::getline(f, line);) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) at_.emplace_back(line.substr(tab + 1), static_cast<uint32_t>(std::strtoul(line.c_str(), nullptr, 10)));
    }
}

uint32_t Positions::of(const std::string& path) const {
    for (const auto& p : at_) if (p.first == path) return p.second;
    return 0;
}

void Positions::note(const std::string& path, uint64_t ms, uint32_t len_sec) {
    if (path.rfind(podcasts_root() + "/", 0) != 0 || path.find('\n') != std::string::npos) return;
    uint32_t sec = static_cast<uint32_t>(ms / 1000);
    if (sec < kEdgeSec) return;
    if (len_sec && sec + kEdgeSec >= len_sec) sec = 0;
    if (sec == of(path)) return;
    at_.erase(std::remove_if(at_.begin(), at_.end(), [&](const auto& p) { return p.first == path; }), at_.end());
    if (sec) at_.emplace_back(path, sec);
    if (at_.size() > kMaxPositions) at_.erase(at_.begin());
    changed_ = true;
}

void Positions::save() {
    if (!changed_) return;
    std::string text;
    for (const auto& p : at_) text += std::to_string(p.second) + "\t" + p.first + "\n";
    if (write_file(positions_path(), text, 0644)) changed_ = false;
}

IndexKey read_index_key() {
    std::istringstream f(read_file(key_path()));
    IndexKey k;
    f >> k.key >> k.secret;
    return podparse_key_ok(k.key.c_str(), k.secret.c_str()) ? k : IndexKey{};
}

bool write_index_key(const IndexKey& k) { return write_file(key_path(), k.key + "\n" + k.secret + "\n", 0600); }

} // namespace app
