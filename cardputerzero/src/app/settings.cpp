/* SPDX-License-Identifier: MIT */
#include "settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <vector>

#include "playlist.h"

namespace app {

std::string Settings::path() {
    const char* x = std::getenv("XDG_CONFIG_HOME");
    if (x && *x == '/') return std::string(x) + "/defeatist/settings";
    const char* h = std::getenv("HOME");
    return std::string(h && *h == '/' ? h : "/tmp") + "/.config/defeatist/settings";
}

void Settings::load() {
    std::ifstream f(path());
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "volume") volume = std::clamp(std::atoi(v.c_str()), 0, 100);
        else if (k == "order") order = std::clamp(std::atoi(v.c_str()), 0, static_cast<int>(PLAY_ORDER_REPEAT_ALL));
        else if (k == "replaygain") replaygain = v != "0";
        else if (k == "spin") spin = v != "0";
        else if (k == "crossfade") crossfade = std::clamp(std::atoi(v.c_str()), 0, 12);
        else if (k == "crossfade_album") crossfade_album = v == "1";
        else if (k == "language") language = v;
        else if (k == "folder") folder = v;
        else if (k == "track") track = v;
        else if (k == "station") station = v;
        else if (k == "station_name") station_name = v;
        else if (k == "remote") remote = v == "1";
        else if (k == "fx") fx = v;
        else if (k == "mpd") mpd = v == "1";
        else if (k == "hotspot") hotspot = v == "1";
        else if (k == "hotspot_password") hotspot_password = v;
        else if (k == "remote_port" || k == "mpd_port") {
            if (const int p = std::atoi(v.c_str()); p > 0 && p < 65536) (k == "mpd_port" ? mpd_port : remote_port) = p;
        }
    }
}

bool Settings::save() const {
    const std::string at = path(), tmp = at + ".new";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(at).parent_path(), ec);

    std::vector<std::string> kept;
    {
        std::ifstream f(at);
        for (std::string line; std::getline(f, line);) {
            const std::string k = line.substr(0, line.find('='));
            if (k != "volume" && k != "order" && k != "replaygain" && k != "language" && k != "folder" && k != "track" &&
                k != "station" && k != "station_name" && k != "remote" && k != "remote_port" && k != "mpd" && k != "mpd_port" && k != "fx" && k != "spin" &&
                k != "crossfade" && k != "crossfade_album" && k != "hotspot" && k != "hotspot_password") kept.push_back(line);
        }
    }
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    for (const auto& line : kept) std::fprintf(f, "%s\n", line.c_str());
    std::fprintf(f, "volume=%d\norder=%d\nreplaygain=%d\nremote=%d\nremote_port=%d\nmpd=%d\nmpd_port=%d\n", volume, order, replaygain, remote,
                 remote_port, mpd, mpd_port);
    std::fprintf(f, "spin=%d\ncrossfade=%d\ncrossfade_album=%d\n", spin, crossfade, crossfade_album);
    if (!fx.empty()) std::fprintf(f, "fx=%s\n", fx.c_str());
    std::fprintf(f, "hotspot=%d\n", hotspot);
    if (!hotspot_password.empty() && hotspot_password.find('\n') == std::string::npos) std::fprintf(f, "hotspot_password=%s\n", hotspot_password.c_str());
    if (!language.empty()) std::fprintf(f, "language=%s\n", language.c_str());
    /* A name with a line break in it cannot be a line. */
    if (folder.find('\n') == std::string::npos) std::fprintf(f, "folder=%s\n", folder.c_str());
    if (track.find('\n') == std::string::npos) std::fprintf(f, "track=%s\n", track.c_str());
    if (!station.empty() && (station + station_name).find('\n') == std::string::npos) {
        std::fprintf(f, "station=%s\nstation_name=%s\n", station.c_str(), station_name.c_str());
    }
    const bool ok = std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (std::fclose(f) != 0 || !ok) return false;
    return std::rename(tmp.c_str(), at.c_str()) == 0;
}

} // namespace app
