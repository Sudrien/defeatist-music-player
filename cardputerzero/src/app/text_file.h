/*
 * text_file.h -- the small files the app keeps, read and written whole.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace app {

/* Beside it and moved over; its folder is made. */
inline bool write_file(const std::string& at, const std::string& text, mode_t mode) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(at).parent_path(), ec);
    const std::string tmp = at + ".new";
    std::remove(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) return false;
    bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok && std::rename(tmp.c_str(), at.c_str()) == 0) return true;
    std::remove(tmp.c_str());
    return false;
}

inline std::string read_file(const std::string& at) {
    std::ifstream f(at, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

} // namespace app
