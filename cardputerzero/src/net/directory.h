/*
 * directory.h -- radio-browser.info, by the Tab5's rules for it
 * (radiobrowser.h): its mirrors, 400 ms between requests, an answer kept
 * five minutes, and a station counted when it is heard.
 *
 * One thread asks. `DEFEATIST_DIRECTORY`, a URL, is asked instead of the
 * mirrors, for tests and pictures.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include "i18n.h"           /* radiobrowser.h's, which does not say this */
#include "radiobrowser.h"
#include "stationlist.h"
}

namespace net {

class Directory {
public:
    enum class State { Asking, Here, NoAnswer };

    Directory();
    ~Directory();

    /* Ask for a list: up to 50, the most voted first. The one before is
     * forgotten. */
    void ask(radiobrowser_kind_t kind, const std::string& value);
    /* What it came to. `version` moves with each change. */
    State answer(std::vector<station_t>& out, uint32_t& version);
    void count_play(const std::string& uuid);

private:
    void run();
    bool fetch(const std::string& path, std::string& body);

    struct Kept { int64_t at_us; std::vector<station_t> list; };
    std::map<std::string, Kept> cache_;     /* the thread's */
    int64_t last_us_ = 0;

    std::mutex m_;
    std::condition_variable cv_;
    std::string wanted_, played_;           /* paths to ask for */
    State state_ = State::NoAnswer;
    std::vector<station_t> list_;
    uint32_t version_ = 0;
    std::atomic<bool> quit_{false};
    std::thread thread_;
};

} // namespace net
