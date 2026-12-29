/*
 * music_source.h -- what is on the listener's music server: its artists,
 * their albums, the newest, a search, and an album's songs, each with the
 * address it is fetched from.
 *
 * One thread asks, one thing at a time, the last one wanted, as
 * pod_source.h.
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

#include "music_server.h"

namespace net {

struct Artist { std::string id, name; };
struct Album { std::string id, name, artist; int year = 0; };
struct Song {
    std::string title, url;
    std::string folder, file, ext;      /* where it goes; ext "" if it is of a kind not played */
    int duration = 0;                   /* seconds; 0: not said */
    std::string path() const { return folder + "/" + file + "." + ext; }
};

class MusicSource {
public:
    enum class State { Asking, Here, NoAnswer, NotOne, Refused, Gone };
    /* Hello: whether it is there, and takes the user and the password. */
    enum class What { Nothing, Hello, Artists, AlbumsOf, Newest, Search, SongsOf };

    MusicSource();
    ~MusicSource();

    /* `about`: an artist's or an album's id, or what to search for. */
    void ask(What what, const app::MusicServer& s, const std::string& about = "");

    struct Answer {
        State state = State::Here;
        std::vector<Artist> artists;
        std::vector<Album> albums;
        std::vector<Song> songs;
    };
    /* `version` moves with each change; `out` is left alone without one. */
    void answer(Answer& out, uint32_t& version);

private:
    struct Want { What what = What::Nothing; app::MusicServer server; std::string about; };
    void run();
    Answer fetch(const Want& w);

    std::mutex m_;
    std::condition_variable cv_;
    Want want_;
    Answer answer_;
    uint32_t version_ = 0;
    std::atomic<bool> quit_{false};
    std::atomic<bool> stale_{false};        /* something else is wanted now */
    std::thread thread_;
};

} // namespace net
