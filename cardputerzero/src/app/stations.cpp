/* SPDX-License-Identifier: MIT */
#include "stations.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unistd.h>

namespace app {
namespace {

std::mutex s_writing;       /* the screen and the web page both do */

std::string read_all() {
    std::ifstream f(stations_path(), std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

/* Beside it and moved over, as the settings are. */
bool write_all(const std::string& text) {
    std::error_code ec;
    /* A link to a file elsewhere stays one. */
    std::filesystem::path at = stations_path();
    if (const auto real = std::filesystem::canonical(at, ec); !ec) at = real;
    std::filesystem::create_directories(at.parent_path(), ec);
    const std::string tmp = at.string() + ".new";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size() && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (std::fclose(f) != 0 || !ok) {
        std::remove(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), at.c_str()) == 0;
}

std::vector<station_t> parse(const std::string& text) {
    std::vector<station_t> v(STATIONLIST_MAX);
    v.resize(static_cast<size_t>(stationlist_parse(text.data(), text.size(), v.data(), STATIONLIST_MAX, nullptr)));
    return v;
}

} // namespace

std::string stations_path() {
    const char* h = std::getenv("HOME");
    return std::string(h && *h == '/' ? h : "/tmp") + "/Music/stations.m3u";
}

std::vector<station_t> read_stations() { return parse(read_all()); }

bool is_kept(const std::vector<station_t>& kept, const std::string& url) {
    return std::any_of(kept.begin(), kept.end(), [&](const station_t& s) { return url == s.url; });
}

bool keep_station(const station_t& s) {
    std::lock_guard<std::mutex> l(s_writing);
    std::string text = read_all();
    const auto kept = parse(text);
    if (is_kept(kept, s.url)) return true;
    if (kept.size() >= STATIONLIST_MAX) return false;
    char entry[STATION_NAME_MAX + STATION_URL_MAX + 32];
    if (!station_entry(station_name_ok(s.name) ? s.name : "", s.url, entry, sizeof entry)) return false;
    if (text.empty()) text = "#EXTM3U\n";
    else if (text.back() != '\n') text += '\n';
    if (s.uuid[0]) text += std::string("#RADIOBROWSERUUID:") + s.uuid + "\n";
    return write_all(text + entry);
}

/* Its URL's line, and the two kinds above it that are an entry's. */
bool drop_station(const std::string& url) {
    std::lock_guard<std::mutex> l(s_writing);
    std::istringstream in(read_all());
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        std::string t = line;
        if (station_trim(t.data()) != url) {
            lines.push_back(line);
            continue;
        }
        while (!lines.empty() && (lines.back().rfind("#EXTINF", 0) == 0 || lines.back().rfind("#RADIOBROWSERUUID:", 0) == 0)) lines.pop_back();
    }
    std::string text;
    for (const auto& l : lines) text += l + "\n";
    return write_all(text);
}

} // namespace app
