/* SPDX-License-Identifier: MIT */
#include "music_server.h"

#include <cstdlib>
#include <filesystem>
#include <random>
#include <sstream>

#include "podparse.h"
#include "settings.h"
#include "subsonic.h"
#include "text_file.h"

namespace app {
namespace {

std::string server_path() { return std::filesystem::path(Settings::path()).parent_path().string() + "/musicserver"; }

/* podpath.h's, but not a hidden one: "...And Justice" is a folder to see. */
std::string safe(const std::string& name) {
    char b[PODPARSE_NAME];
    podparse_folder(name.c_str(), b);
    if (b[0] == '.') b[0] = '_';
    return b;
}

bool is_hex(const std::string& s) { return !s.empty() && s.size() < SUBSONIC_HEX && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

} // namespace

MusicServer music_server(const std::string& address, const std::string& user, const std::string& password) {
    MusicServer s;
    char base[SUBSONIC_BASE_MAX], hex[SUBSONIC_HEX];
    if (user.empty() || !subsonic_base(address.c_str(), base, sizeof base)) return s;
    std::random_device any;
    for (int i = 0; i < 16; i++) s.salt += "0123456789abcdef"[any() & 15];
    subsonic_md5(password.c_str(), s.salt.c_str(), hex);
    s.base = base;
    s.user = user;
    s.token = hex;
    return s;
}

MusicServer read_music_server() {
    std::istringstream f(read_file(server_path()));
    MusicServer s;
    char base[SUBSONIC_BASE_MAX];
    std::getline(f, s.base);
    std::getline(f, s.user);
    std::getline(f, s.token);
    std::getline(f, s.salt);
    return subsonic_base(s.base.c_str(), base, sizeof base) && !s.user.empty() && is_hex(s.token) && is_hex(s.salt) ? s : MusicServer{};
}

bool write_music_server(const MusicServer& s) {
    return write_file(server_path(), s.base + "\n" + s.user + "\n" + s.token + "\n" + s.salt + "\n", 0600);
}

bool forget_music_server() { return std::remove(server_path().c_str()) == 0; }

std::string album_folder(const std::string& artist, const std::string& album) {
    const char* h = std::getenv("HOME");
    return std::string(h && *h == '/' ? h : "/tmp") + "/Music/" + safe(artist) + "/" + safe(album);
}

std::string song_file(int disc, int track, const std::string& title, bool discs) {
    char n[32] = "";
    if (track > 0 && discs) std::snprintf(n, sizeof n, "%d-%02d ", disc > 0 ? disc : 1, track);
    else if (track > 0) std::snprintf(n, sizeof n, "%02d ", track);
    return safe(n + title);
}

} // namespace app
