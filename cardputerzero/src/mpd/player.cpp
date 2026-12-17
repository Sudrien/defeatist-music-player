/*
 * player.cpp -- mpd_side.h's C++: the folders that are its volumes, and the
 * kept stations, each of the thread that asks.
 *
 * SPDX-License-Identifier: MIT
 */
#include "player.h"

#include <filesystem>

#include "folder.h"
#include "lan.h"
#include "podcasts.h"
#include "settings.h"
#include "stations.h"
#include "vfs.h"

static std::vector<station_t> s_stations;       /* the server's thread's */

extern "C" {
bool mpdside_peer_ok(int fd) { return net::peer_on_link(fd); }
int player_stations_read() {
    s_stations = app::read_stations();
    return static_cast<int>(s_stations.size());
}
bool player_station_get(int i, station_t* out) {
    if (i < 0 || static_cast<size_t>(i) >= s_stations.size()) return false;
    *out = s_stations[static_cast<size_t>(i)];
    return true;
}
bool player_station_keep(const char* name, const char* url) {
    station_t s{};
    std::snprintf(s.name, sizeof s.name, "%s", name);
    std::snprintf(s.url, sizeof s.url, "%s", url);
    return app::keep_station(s);
}
}

namespace mpd {

Server::Server() { mpdside_init((app::Settings::path().substr(0, app::Settings::path().rfind('/') + 1) + "mpd_addresses").c_str()); }
Server::~Server() { mpdside_end(); }

void Server::set(bool on, int port) {
    on_ = on;
    port_ = port;
    since_ = 0;
}

void Server::look(bool second) {
    if (second) {          /* also when off: the favorites are named by them */
        if (on_) at_ = net::own_address();
        std::error_code ec;
        const char* h = std::getenv("HOME");
        const std::string music = std::string(h && *h == '/' ? h : "/tmp") + "/Music", podcasts = app::podcasts_root();
        const auto drives = app::drives();
        const std::string drive = drives.empty() ? "" : drives[0].path;
        vfs_set_volumes(std::filesystem::is_directory(music, ec) ? music.c_str() : "",
                        std::filesystem::is_directory(podcasts, ec) ? podcasts.c_str() : "", drive.c_str());
        if (drive != drive_) {
            gone_ = drive_;
            drive_ = drive;
            if (on_) mpdside_media_changed();
        }
        since_++;
    }
    up_ = mpdside_poll(on_, port_, at_.c_str());
}

Server::State Server::state() const {
    return !on_ ? State::Off : up_ ? State::On : at_.empty() ? State::NoNetwork : since_ > 3 ? State::Failed : State::Starting;
}

std::string Server::address() const { return at_.empty() ? "" : at_ + ":" + std::to_string(port_); }

} // namespace mpd
