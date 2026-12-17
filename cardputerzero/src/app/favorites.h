/*
 * favorites.h -- the tracks with a star: the playlist "Favorites" beside an
 * MPD app's, ~/Music/Playlists/Favorites.m3u, with its names for the files
 * ("sd/Album/01.flac"), so that either may change it.
 *
 * A station's star is its being kept (stations.h).
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

namespace app {

/* Real paths, in the list's order; those that are not there now left out. */
std::vector<std::string> read_favorites();
/* Whether it has a name that can go in: it is in the music or the podcasts,
 * or on the drive. */
bool can_be_favorite(const std::string& path);
bool is_favorite(const std::string& path);
/* At the end, or every one of it out. False if it could not be written. */
bool set_favorite(const std::string& path, bool on);

} // namespace app
