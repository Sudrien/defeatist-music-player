/*
 * music_server.h -- the listener's own music server (subsonic.h), and where
 * on the card its songs go:
 *
 *   ~/Music/<album's artist>/<album>/01 <song>.flac
 *   ~/Music/<...>/<album>/2-01 <song>.flac         of several discs
 *
 * which are files as any there: in the Files page, a browser's, and MPD's.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

namespace app {

/* The password is not in it, nor kept: `token` is made from it and stands
 * for it, here and nowhere else, until it is changed on the server. One
 * salt for good, so that a song's address is the same each time. */
struct MusicServer {
    std::string base, user, token, salt;
    bool set() const { return !base.empty(); }
};

/* From what was typed; not set() if the address is none. */
MusicServer music_server(const std::string& address, const std::string& user, const std::string& password);

/* $XDG_CONFIG_HOME/defeatist/musicserver, a line each; 0600. */
MusicServer read_music_server();
bool write_music_server(const MusicServer& s);
bool forget_music_server();

std::string album_folder(const std::string& artist, const std::string& album);
/* With no extension. `discs`: whether its album has several. */
std::string song_file(int disc, int track, const std::string& title, bool discs);

} // namespace app
