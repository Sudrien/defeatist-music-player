/*
 * flac_file.h -- a recording's file: the Tab5's encoder (flacenc.c) over a
 * file that can be played up to where it got to, whatever ends it.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

struct flacenc;

namespace app {

/* ~/Music/Recordings, made if it is not there; "" if it cannot be. */
std::string recordings_folder();
/* "2026-12-16 18.04.33.flac" in `dir`, by the clock, and " (2)" after it if
 * there is one: FAT has no colons. */
std::string recording_name(const std::string& dir);

class FlacFile {
public:
    FlacFile() = default;
    ~FlacFile() { close(); }
    FlacFile(const FlacFile&) = delete;
    FlacFile& operator=(const FlacFile&) = delete;

    /* `bits` 16 or 24, `channels` 1 or 2. */
    bool open(const std::string& path, unsigned channels, unsigned bits, uint32_t rate);
    /* Interleaved, the sample in the low `bits`. False once the disk refused. */
    bool write(const int32_t* pcm, unsigned frames);
    /* Onto the card, so that a battery pulled out costs what came since. */
    bool sync();
    /* Puts the length in. False if any of it was not written; what was is
     * kept, and plays. */
    bool close();

    bool is_open() const { return file_ != nullptr; }
    uint64_t frames() const { return frames_; }
    uint64_t bytes() const { return bytes_; }       /* of the file, so far */

private:
    flacenc* encoder_ = nullptr;
    std::FILE* file_ = nullptr;
    uint64_t frames_ = 0, bytes_ = 0;
    bool ok_ = false;
};

} // namespace app
