/*
 * info_check.cpp -- tags and covers, as the playback page asks for them.
 *
 *     info_check <test_audio_files> <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "../src/ui/shared_start.h"
#include "track_info.h"

namespace fs = std::filesystem;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static app::TrackInfo ask(app::TrackInfoReader& r, const fs::path& p) {
    app::TrackInfo t;
    r.want(p);
    for (int i = 0; i < 10000 && !r.take(t); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(t.path == p.string(), "no answer for %s", p.c_str());
    return t;
}

/* A BMP of one colour. */
static void write_bmp(const fs::path& p, uint32_t w, uint32_t h, const char* bgr) {
    const uint32_t row = (w * 3 + 3) / 4 * 4;
    std::string b(54, '\0');
    const auto u32 = [&](size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); };
    b[0] = 'B'; b[1] = 'M';
    u32(2, 54 + row * h); u32(10, 54); u32(14, 40); u32(18, w); u32(22, h);
    b[26] = 1; b[28] = 24;
    for (uint32_t y = 0; y < h; y++) {
        std::string line;
        for (uint32_t x = 0; x < w; x++) line.append(bgr, 3);
        line.resize(row);
        b += line;
    }
    std::ofstream(p, std::ios::binary) << b;
}

static void starts() {
    const auto of = [](const std::vector<std::string>& v) {
        std::vector<const std::string*> p;
        for (const auto& s : v) p.push_back(&s);
        return static_cast<int>(ui::shared_start(p));
    };
    const std::string a = "Advent_Chamber_Orchestra_-_";
    CHECK(of({a + "04_-_Mozart.mp3", a + "05_-_Handel.mp3", a + "06_-_Bach.mp3"}) == static_cast<int>(a.size()), "a number is cut");
    CHECK(of({"01.mp3", "02.mp3", "03.mp3"}) == 0 && of({"Band - 1.mp3", "Band - 2.mp3"}) == 0, "too short to leave out");
    CHECK(of({a + "04.mp3"}) == 0 && of({}) == 0, "one is not several");
    CHECK(of({"The Longest End", "The Longest End Again"}) == 0 && of({"The Longest Name", "The Longest Name Again"}) == 12, "one has next to nothing left");
    CHECK(of({"Pneumonoultra", "Pneumonoultramicro"}) == 0, "inside a word");
    CHECK(of({"音楽の部屋 第一回 朝", "音楽の部屋 第二回 夜"}) == 16, "inside a character: %d", of({"音楽の部屋 第一回 朝", "音楽の部屋 第二回 夜"}));
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const fs::path files = argv[1], dir = argv[2];
    fs::remove_all(dir);
    fs::create_directories(dir);
    starts();
    app::TrackInfoReader r;

    app::TrackInfo t = ask(r, files / "12 mp3-bigart-noxing.mp3");
    CHECK(t.w == 120 && t.h == 120 && t.bgrx.size() == 120 * 120 * 4, "its own cover came as %d x %d", t.w, t.h);
    CHECK(t.title == "12 mp3-bigart-noxing" && t.kind == "MP3", "'%s', %s", t.title.c_str(), t.kind.c_str());

    t = ask(r, files / "56 ape-apev2-tag.ape");
    CHECK(t.title == "ape-apev2-tag" && t.artist == "Defeatist test files" && t.album == "m5tab5 test_audio_files",
          "tags: '%s' '%s' '%s'", t.title.c_str(), t.artist.c_str(), t.album.c_str());

    t = ask(r, files / "61 wavpack.wv");
    CHECK(t.title == "wavpack" && t.artist == "Defeatist test files" && t.kind == "WV", "WavPack's: '%s' '%s', %s",
          t.title.c_str(), t.artist.c_str(), t.kind.c_str());

    t = ask(r, files / "66 midi-band.kar");
    CHECK(t.title == "Eight Bars" && t.artist == "Defeatist test files" && t.kind == "KAR", "a karaoke file's: '%s' '%s', %s",
          t.title.c_str(), t.artist.c_str(), t.kind.c_str());
    t = ask(r, files / "65 midi.mid");
    CHECK(t.title == "MIDI test" && t.kind == "MID", "a MIDI file's: '%s', %s", t.title.c_str(), t.kind.c_str());

    t = ask(r, files / "22 cue-flac-image.cue#02");
    CHECK(t.title == "Two Beeps" && t.artist == "Landmark Ensemble" && t.album == "Six Marks", "a sheet's track: '%s' '%s' '%s'",
          t.title.c_str(), t.artist.c_str(), t.album.c_str());

    /* Beside the file: the episode's own before the folder's, any case. */
    fs::copy_file(files / "13 flac-short-3s.flac", dir / "a.flac");
    t = ask(r, dir / "a.flac");
    CHECK(t.w == 0, "a cover from nowhere");
    write_bmp(dir / "COVER.JPG", 300, 150, "\x10\x80\xf0");
    t = ask(r, dir / "a.flac");
    CHECK(t.w == 120 && t.h == 60, "the folder's is %d x %d", t.w, t.h);
    if (t.w) CHECK(t.bgrx[0] == 0x10 && t.bgrx[1] == 0x80 && t.bgrx[2] == 0xf0, "its colour: %d %d %d", t.bgrx[0], t.bgrx[1], t.bgrx[2]);
    write_bmp(dir / ".a.flac.jpg", 7, 70, "\x01\x02\x03");
    t = ask(r, dir / "a.flac");
    CHECK(t.w == 12 && t.h == 120, "its own is %d x %d", t.w, t.h);

    /* Not a picture; not a file. */
    std::ofstream(dir / ".a.flac.jpg", std::ios::binary) << "\xFF\xD8nothing";
    t = ask(r, dir / "a.flac");
    CHECK(t.w == 120 && t.h == 60, "a broken one hid the folder's");
    t = ask(r, dir / "none" / "gone.ogg");
    CHECK(t.w == 0 && t.title == "gone" && t.kind == "OGG", "a file that is not there");

    /* Only the last is answered. */
    r.want(files / "12 mp3-bigart-noxing.mp3");
    ask(r, dir / "a.flac");
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
