/* SPDX-License-Identifier: MIT */
#include "flac_file.h"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <unistd.h>

extern "C" {
#include "flacenc.h"
}

namespace app {

std::string recordings_folder() {
    const char* h = std::getenv("HOME");
    const std::string dir = std::string(h && *h == '/' ? h : "/tmp") + "/Music/Recordings";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return std::filesystem::is_directory(dir, ec) ? dir : "";
}

std::string recording_name(const std::string& dir) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H.%M.%S", &tm);
    std::string path = dir + "/" + b + ".flac";
    std::error_code ec;
    for (int i = 2; std::filesystem::exists(path, ec); i++) path = dir + "/" + b + " (" + std::to_string(i) + ").flac";
    return path;
}

bool FlacFile::open(const std::string& path, unsigned channels, unsigned bits, uint32_t rate) {
    close();
    frames_ = bytes_ = 0;
    file_ = std::fopen(path.c_str(), "wbx");
    if (!file_) return false;
    encoder_ = flacenc_open(channels, bits, rate, FLACENC_MAX_BLOCK, [](void* me, const uint8_t* p, size_t n) {
        auto* f = static_cast<FlacFile*>(me);
        f->bytes_ += n;
        return std::fwrite(p, 1, n, f->file_) == n;
    }, this);
    ok_ = encoder_ && std::fflush(file_) == 0;
    if (ok_) return true;
    close();
    unlink(path.c_str());
    return false;
}

bool FlacFile::write(const int32_t* pcm, unsigned frames) {
    if (!ok_) return false;
    ok_ = flacenc_write(encoder_, pcm, frames);
    if (ok_) frames_ += frames;
    return ok_;
}

bool FlacFile::sync() {
    ok_ = ok_ && std::fflush(file_) == 0 && fdatasync(fileno(file_)) == 0;
    return ok_;
}

bool FlacFile::close() {
    if (!file_) return ok_;
    uint8_t info[FLACENC_STREAMINFO_BYTES];
    const bool ended = encoder_ && flacenc_close(encoder_, ok_ ? info : nullptr) && ok_;
    encoder_ = nullptr;
    /* Without it, a file that a full card cut short is one whose length is
     * not known: still a good one. */
    if (ended && std::fflush(file_) == 0 && std::fseek(file_, FLACENC_STREAMINFO_OFFSET, SEEK_SET) == 0) {
        ok_ = std::fwrite(info, 1, sizeof info, file_) == sizeof info && std::fflush(file_) == 0 && fsync(fileno(file_)) == 0;
    } else {
        ok_ = false;
    }
    ok_ = std::fclose(file_) == 0 && ok_;
    file_ = nullptr;
    return ok_;
}

} // namespace app
