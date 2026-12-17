/* SPDX-License-Identifier: MIT */
#include "favorites.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "mpd_side.h"
#include "vfs.h"

namespace app {
namespace {

constexpr const char* kFolder = "/sd/Playlists";
constexpr const char* kFile = "/sd/Playlists/Favorites.m3u";

std::string real(const char* path) {
    char b[4096];
    return vfs_to_real(path, b, sizeof b) && std::string(b) != path ? b : "";
}

/* "sd/...", or "" */
std::string name_of(const std::string& path) {
    char b[4096];
    return vfs_from_real(path.c_str(), b, sizeof b) && path.find('\n') == std::string::npos ? b + 1 : "";
}

std::vector<std::string> lines() {
    std::vector<std::string> v;
    std::ifstream f(real(kFile));
    for (std::string l; std::getline(f, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        v.push_back(l);
    }
    return v;
}

} // namespace

std::vector<std::string> read_favorites() {
    std::vector<std::string> v;
    mpdside_playlist(kFile, [](void* to, const char* track) {
        static_cast<std::vector<std::string>*>(to)->push_back(track);
        return true;
    }, &v);
    return v;
}

bool can_be_favorite(const std::string& path) { return !name_of(path).empty() && !real(kFile).empty(); }

bool is_favorite(const std::string& path) {
    const std::string name = name_of(path);
    if (!name.empty()) for (const auto& l : lines()) if (l == name || l == "/" + name) return true;
    return false;
}

bool set_favorite(const std::string& path, bool on) {
    const std::string name = name_of(path), at = real(kFile);
    if (name.empty() || at.empty()) return false;
    std::string text;
    for (const auto& l : lines()) if (l != name && l != "/" + name) text += l + "\n";
    if (on) text += name + "\n";
    std::error_code ec;
    std::filesystem::create_directories(real(kFolder), ec);
    const std::string tmp = at + ".new";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size() && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (std::fclose(f) != 0 || !ok || std::rename(tmp.c_str(), at.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace app
