/*
 * downloads.h -- episodes fetched to the card, one after another. Each is
 * written under ~/Podcasts/.partial and moved into its podcast's folder
 * when the last byte is on the card, so what is there is always whole.
 *
 * A drop is gone on from where it was, by netplan.h's waits, if the server
 * says it is still the same file; else it is begun again. What was not
 * finished when the app closes is thrown away.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace net {

class Downloads {
public:
    enum class State { None, Waiting, Running, Done, Full, Failed };
    struct Item {
        std::string url, folder, file;
        State state = State::Waiting;
        int percent = -1;           /* -1: the server did not say how long */
        std::string path;           /* when done */
        int64_t got = 0, whole = -1;    /* bytes */
        std::string ext;            /* the file's, where it is known; empty: from the address or the reply */
    };

    Downloads();
    ~Downloads();

    void add(const std::string& url, const std::string& folder, const std::string& file, const std::string& ext = "");
    /* Waiting, running or failed: no longer. */
    void cancel(const std::string& url);
    Item look(const std::string& url);
    bool busy();
    /* The one running, or the first that waits: None if there is none. */
    Item current();
    /* Each that ended, once. */
    bool take_ended(Item& out);

private:
    void run();
    State fetch(const Item& i, std::string& path);
    void set_progress(const std::string& url, int64_t got, int64_t whole);

    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Item> items_;
    std::deque<Item> ended_;
    std::string now_;
    bool quit_ = false;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace net
