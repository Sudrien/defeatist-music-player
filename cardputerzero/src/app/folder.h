/*
 * folder.h -- what is in a folder, for the Files page: folders, then what
 * the decoder plays, as playlist_load_dir() will list it when one of them
 * is chosen -- a cue sheet's tracks in place of the file they are cut
 * from, and no hidden files.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

namespace app {

struct Entry {
    std::string name;       /* what is shown */
    std::string path;
    bool folder = false;
};

/* False if it cannot be read. */
bool read_folder(const std::string& dir, std::vector<Entry>& out);

/* Where to start from: the music folder, home, and each drive and card
 * mounted under /media, /run/media or /mnt. */
std::vector<Entry> places();

/* Whether `dir` is one of places(): what is above it is the list of them. */
bool is_place(const std::string& dir);

} // namespace app
