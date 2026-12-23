/*
 * measure.h -- how loud a file is, and its wave, found before it is played.
 *
 * The Tab5 measures a track while it plays it through; here there is time
 * to decode it ahead. That is a process of its own, `defeatist --measure
 * <file>`: the Tab5's decoder is not for two threads at once, and a
 * process can be nice, and be ended in the middle. It writes the Tab5's
 * sidecar, ".<file>.rgcache" (replaygain.h), so each device has what the
 * other has measured, and prints the same, for where nothing can be
 * written.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace app {

struct Measured {
    bool known = false;             /* false: looked at, and nothing to say */
    float gain_db = 0;
    std::vector<uint8_t> wave;      /* the loudest of each part, 0 to 255 */
};

/* The other process's main(). */
int measure_main(const char* path);

class Measurer {
public:
    Measurer();
    ~Measurer();
    /* These, the first first, and no longer any that is not here. */
    void want(std::vector<std::string> paths);
    /* Whether `path` has been looked at, and what was found. */
    bool find(const std::string& path, Measured& out) const;
    /* It has another audio track now: what was found is not of it. */
    void forget(const std::string& path);

private:
    void run();
    bool measure(const std::string& path, Measured& out);
    bool still_wanted(const std::string& path) const;

    mutable std::mutex m_;
    std::condition_variable cv_;
    std::vector<std::string> wanted_;
    std::map<std::string, Measured> found_;
    std::string at_;                /* being looked at */
    bool stale_ = false;            /* and forgotten since that began */
    bool quit_ = false;
    std::thread thread_;
};

} // namespace app
