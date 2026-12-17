/*
 * track_info.h -- what the playback page says of a file: title, artist,
 * album and cover, read on a thread of its own.
 *
 * By libavformat rather than the Tab5's covertag.c, whose ID3 half is in
 * one file with its screen: so every format the player has is covered. A
 * cue sheet's track and the pictures beside a file are by the Tab5's rules
 * (cuedir.h, folderart.h). The file's own picture is first, as there.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace app {

struct TrackInfo {
    std::string path, title, artist, album;
    std::string kind;                   /* "FLAC" */
    int w = 0, h = 0;                   /* the cover's, within kSide; 0: none */
    std::vector<uint8_t> bgrx;
};

class TrackInfoReader {
public:
    static constexpr int kSide = 120;
    TrackInfoReader();
    ~TrackInfoReader();
    void want(const std::string& path);     /* instead of the one before */
    bool take(TrackInfo& out);              /* true when it has come */

private:
    void run();
    std::mutex m_;
    std::condition_variable cv_;
    std::string wanted_;
    TrackInfo info_;
    bool ready_ = false, quit_ = false;
    std::thread thread_;
};

/* The same cover as the file has it, for a browser to draw, and what kind
 * it is ("image/jpeg"). False: there is none. */
bool cover_bytes(const std::string& path, std::string& out, std::string& type);

/* What can be said of a file at once, from its name. */
TrackInfo info_from_name(const std::string& path);

} // namespace app
