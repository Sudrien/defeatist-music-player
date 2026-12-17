/*
 * record_check.cpp -- a recording's file: what went in comes out of the
 * decoder, also from one that was never closed, as after a battery is pulled
 * out, and from one that a full card cut short.
 *
 *     record_check <scratch folder>
 *
 * With --live <seconds> it records from what the system has, for
 * tools/record-test.sh, and says how that ended.
 *
 * SPDX-License-Identifier: MIT
 */
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <vector>

#include "audio_record.h"
#include "decoder.h"
#include "esp_log.h"
#include "flac_file.h"

namespace fs = std::filesystem;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static std::vector<int32_t> noise(size_t n, unsigned bits) {
    std::vector<int32_t> v(n);
    uint32_t x = 12345;
    int32_t level = 0;
    for (auto& s : v) {
        x = x * 1664525u + 1013904223u;
        level = level * 15 / 16 + static_cast<int32_t>(x >> 8) % 2000 - 1000;
        s = bits == 24 ? level * 256 + static_cast<int32_t>(x >> 24) : level;
    }
    return v;
}

/* The decoder gives 16 bits, and one channel as it is. */
static std::vector<int16_t> decoded(const fs::path& p, decoder_info_t& info) {
    std::vector<int16_t> all, some(DECODER_MAX_INT16);
    decoder_t* d = decoder_open(p.c_str());
    if (!d) return all;
    for (int n; (n = decoder_read(d, some.data(), static_cast<int>(some.size()), &info)) > 0;) {
        all.insert(all.end(), some.begin(), some.begin() + n);
    }
    decoder_close(d);
    return all;
}

static size_t same(const std::vector<int16_t>& got, const std::vector<int32_t>& want, unsigned bits) {
    size_t i = 0;
    const int off = bits == 24 ? 1 : 0;      /* 24 bits are rounded on the way */
    while (i < got.size() && i < want.size() && std::abs(got[i] - (want[i] >> (bits - 16))) <= off) i++;
    return i;
}

static void round_trip(const fs::path& dir, unsigned channels, unsigned bits, uint32_t rate) {
    const fs::path p = dir / "a.flac";
    fs::remove(p);
    const auto pcm = noise(size_t{rate} * 3 * channels + channels * 7, bits);
    app::FlacFile f;
    CHECK(f.open(p, channels, bits, rate), "it would not open");
    for (size_t at = 0; at < pcm.size();) {
        const size_t n = std::min<size_t>(pcm.size() - at, 1777 * channels);
        CHECK(f.write(&pcm[at], static_cast<unsigned>(n / channels)), "write");
        at += n;
    }
    CHECK(f.close() && f.frames() == pcm.size() / channels, "close");
    CHECK(f.bytes() == fs::file_size(p), "%llu bytes", static_cast<unsigned long long>(f.bytes()));
    decoder_info_t info{};
    const auto got = decoded(p, info);
    const size_t n = same(got, pcm, bits);
    CHECK(got.size() == pcm.size() && n == pcm.size(), "%u ch %u bit: %zu of %zu samples, the same to %zu", channels, bits, got.size(), pcm.size(), n);
    CHECK(!f.open(p, channels, bits, rate), "one that is there was opened over");
    CHECK(fs::file_size(p) > 1000, "and lost");
}

static void pulled_out(const fs::path& dir) {
    const fs::path p = dir / "b.flac", was = dir / "c.flac";
    fs::remove(p), fs::remove(was);
    const auto pcm = noise(48000 * 4, 24);
    app::FlacFile f;
    f.open(p, 1, 24, 48000);
    f.write(pcm.data(), 48000 * 3);
    CHECK(f.sync(), "sync");
    fs::copy_file(p, was);          /* as the card has it now */
    f.close();
    decoder_info_t info{};
    const auto got = decoded(was, info);
    CHECK(got.size() > 48000 * 28 / 10 && same(got, pcm, 24) == got.size(), "%zu samples of a file never closed", got.size());
}

static void full(const fs::path& dir) {
    const fs::path p = dir / "d.flac";
    fs::remove(p);
    const auto pcm = noise(48000 * 20, 24);
    rlimit was{};
    getrlimit(RLIMIT_FSIZE, &was);
    std::signal(SIGXFSZ, SIG_IGN);
    const rlimit little{500000, was.rlim_max};
    setrlimit(RLIMIT_FSIZE, &little);
    app::FlacFile f;
    f.open(p, 1, 24, 48000);
    bool ok = true;
    for (size_t at = 0; ok && at < pcm.size(); at += 4800) ok = f.write(&pcm[at], 4800);
    CHECK(!ok && !f.close(), "a full card was not noticed");
    setrlimit(RLIMIT_FSIZE, &was);
    decoder_info_t info{};
    const auto got = decoded(p, info);
    CHECK(got.size() > 48000 && same(got, pcm, 24) == got.size(), "%zu samples of a file cut short", got.size());
}

static void names(const fs::path& dir) {
    setenv("HOME", dir.c_str(), 1);
    const std::string r = app::recordings_folder();
    CHECK(r == (dir / "Music/Recordings").string(), "%s", r.c_str());
    const std::string a = app::recording_name(r);
    CHECK(a.size() == r.size() + 25 && a.find(':', r.size()) == std::string::npos, "%s", a.c_str());
    std::fclose(std::fopen(a.c_str(), "w"));
    CHECK(app::recording_name(r) != a, "the name of one that is there");
}

static int live(int seconds) {
    compat_log_level = ESP_LOG_INFO;
    static const char* const why[] = {"nothing", "stopped", "full", "gone", "failed", "not begun"};
    platform::AudioRecord r;
    r.listen(true);
    for (int i = 0; i < 100 && !r.status().open; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r.start();
    platform::RecordEnd e;
    platform::RecordStatus s;
    for (int i = 0; i < seconds * 50 && !e.why; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        e = r.take_end();
        if (const auto now = r.status(); now.recording) s = now;
    }
    r.stop();
    for (int i = 0; i < 250 && !e.why; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        e = r.take_end();
    }
    std::printf("%s|%s|%u|%u|%u|%llu|%d\n", why[e.why], e.path.c_str(), s.rate, s.channels, s.bits,
                static_cast<unsigned long long>(s.lost_ms), s.inputs);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2 && !std::strcmp(argv[1], "--live")) return live(std::atoi(argv[2]));
    if (argc < 2) return 2;
    compat_log_level = ESP_LOG_NONE;
    const fs::path dir = fs::absolute(argv[1]);
    fs::remove_all(dir);
    fs::create_directories(dir);
    for (const unsigned bits : {16u, 24u}) for (const unsigned ch : {1u, 2u}) round_trip(dir, ch, bits, 48000);
    round_trip(dir, 2, 24, 96000);
    pulled_out(dir);
    full(dir);
    names(dir);
    fs::remove_all(dir);
    std::printf(s_fail ? "record: %d failed\n" : "record: ok\n", s_fail);
    return s_fail ? 1 : 0;
}
