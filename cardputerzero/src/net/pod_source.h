/*
 * pod_source.h -- where podcasts and their episodes are asked for: each
 * podcast's own feed, and Podcast Index, with the listener's key, for a
 * search, the most popular, and the podcasts kept by its number.
 *
 * One thread asks, one thing at a time, the last one wanted.
 * `DEFEATIST_PODCASTINDEX`, a URL, stands for https://api.podcastindex.org,
 * for tests and pictures.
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

#include "podcasts.h"

namespace net {

struct Episode {
    std::string title, url;
    std::string file;           /* its name on the card, with no extension */
    int duration = 0;           /* seconds; 0: not said */
    int64_t published = 0, size = 0;    /* unix seconds, bytes; the same */
};

class PodSource {
public:
    enum class State { Asking, Here, NoAnswer, NotAFeed, Refused };

    PodSource();
    ~PodSource();

    void ask_popular(const app::IndexKey& k);
    void ask_search(const std::string& term, const app::IndexKey& k);
    /* `k` is for one with an id. For one without, `s.title` may be empty:
     * the answer has the feed's. */
    void ask_episodes(const app::Show& s, const app::IndexKey& k);

    struct Answer {
        State state = State::Here;
        std::vector<app::Show> shows;       /* of the first two */
        app::Show show;                     /* of the third */
        std::vector<Episode> episodes;
    };
    /* `version` moves with each change; `out` is left alone without one. */
    void answer(Answer& out, uint32_t& version);

private:
    enum class What { Nothing, Popular, Search, Episodes };
    struct Want { What what = What::Nothing; std::string term; app::Show show; app::IndexKey key; };
    void want(Want w);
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
