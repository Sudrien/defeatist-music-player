/*
 * measure_check.cpp -- measuring ahead of playback: the other process, the
 * sidecar, and what is made of it.
 *
 *     measure_check <test_audio_files> <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "fat_date.h"
#include "measure.h"
#include "player_engine.h"
#include "replaygain.h"

namespace fs = std::filesystem;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

template <class F> static bool until(F f, int ms = 30000) {
    for (int i = 0; i < ms; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

/* 1 kHz in both channels, the second half of it `later` times as loud. */
static void write_tone(const fs::path& p, int sec, double level, double later) {
    const uint32_t rate = 48000, frames = rate * static_cast<uint32_t>(sec), n = frames * 4;
    std::ofstream f(p, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
    f << "RIFF"; u32(n + 36); f << "WAVEfmt "; u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16);
    f << "data"; u32(n);
    for (uint32_t i = 0; i < frames; i++) {
        const auto v = static_cast<uint16_t>(std::lrint(32767 * level * (i < frames / 2 ? 1 : later) * std::sin(2 * M_PI * 1000 * i / rate)));
        u16(v); u16(v);
    }
}

static double peak_db(engine::PlayerEngine& e, size_t frames) {
    std::vector<int32_t> x(frames * 2);
    for (size_t at = 0; at < frames;) {
        const size_t n = e.render(&x[at * 2], std::min<size_t>(480, frames - at), 48000);
        at += n;
        if (!n) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    double m = 0;
    for (const int32_t v : x) m = std::max(m, std::fabs(v / 2147483648.0));
    return 20 * std::log10(m);
}

int main(int argc, char** argv) {
    if (argc == 3 && !std::strcmp(argv[1], "--measure")) return app::measure_main(argv[2]);
    if (argc != 3) return 2;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const fs::path files = argv[1], dir = argv[2];
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string loud = dir / "1 loud.wav", quiet = dir / "2 quiet.wav";
    write_tone(loud, 12, 0.5, 1);          /* a 1 kHz sine at -6 dBFS, both channels: -6 LUFS, or near */
    write_tone(quiet, 12, 0.1, 0.25);

    app::Measured m;
    {
        app::Measurer q;
        q.want({loud, quiet});
        CHECK(until([&] { return q.find(loud, m); }), "no answer");
        CHECK(m.known && std::fabs(m.gain_db + 12) < 0.5, "-6 LUFS to -18 is %f dB", static_cast<double>(m.gain_db));
        CHECK(m.wave.size() > 300 && std::abs(m.wave[m.wave.size() / 2] - 127) <= 2, "its wave: %zu, %d", m.wave.size(), m.wave.empty() ? -1 : m.wave[m.wave.size() / 2]);
        CHECK(until([&] { return q.find(quiet, m); }), "no answer for the second");
        CHECK(m.gain_db > 3 && m.gain_db <= 12, "the quiet one is turned up by %f", static_cast<double>(m.gain_db));
        const size_t n = m.wave.size();
        CHECK(n && m.wave[n / 4] > 3 * m.wave[n * 3 / 4], "its halves are %d and %d", m.wave[n / 4], m.wave[n * 3 / 4]);
    }
    const float up = m.gain_db;
    const auto rg = std::make_unique<replaygain_t>();
    CHECK(replaygain_load(loud.c_str(), rg.get()) && rg->loudness.present && rg->waveform.present && rg->fade.present, "no sidecar");
    CHECK(rg->waveform.sec == 12, "it says %u s", rg->waveform.sec);

    /* Read back, not measured again. */
    rg->loudness.integrated_lufs = -10;
    replaygain_write(loud.c_str(), rg.get());
    {
        app::Measurer q;
        q.want({loud});
        CHECK(until([&] { return q.find(loud, m); }) && std::fabs(m.gain_db + 8) < 0.01, "the sidecar is not believed: %f", static_cast<double>(m.gain_db));
    }

    /* From a track's first sample, and where one that plays is told late. */
    {
        engine::PlayerEngine e;
        e.set_replaygain(true);
        e.open(loud);
        CHECK(std::fabs(peak_db(e, 4800) + 6.02 + 8) < 0.1, "the start is not at its gain");
        e.seek(6);
        until([&] { return e.status().pos_ms >= 6000; });
        peak_db(e, 480);
        CHECK(std::fabs(peak_db(e, 4800) + 6.02 + 8) < 0.1, "a seek loses it");
        e.set_track_gain(loud, 0);
        peak_db(e, 480);
        CHECK(std::fabs(peak_db(e, 4800) + 14.02 - 0.44) < 0.2, "0.11 s of a glide is not 0.44 dB");
        peak_db(e, 48000 * 2);
        CHECK(std::fabs(peak_db(e, 4800) + 6.02) < 0.1, "it does not get there");
        e.set_replaygain(false);
        e.next();
        until([&] { return e.status().path == quiet; });
        peak_db(e, 4800);
        CHECK(std::fabs(peak_db(e, 4800) + 20) < 0.1, "off is not off");
    }
    {
        engine::PlayerEngine e;
        e.set_replaygain(true);
        e.open(quiet);
        CHECK(std::fabs(peak_db(e, 4800) + 20 - static_cast<double>(up)) < 0.1, "not turned up by %f", static_cast<double>(up));
    }

    /* A sheet's track is measured by itself; what does not play is given up. */
    for (const char* n : {"22 cue-flac-image.cue", "22 cue-flac-image.flac"}) fs::copy_file(files / n, dir / n);
    const std::string cue = dir / "22 cue-flac-image.cue#02", bad = dir / "bad.flac";
    std::ofstream(bad) << "junk";
    {
        app::Measurer q;
        q.want({bad, cue});
        CHECK(until([&] { return q.find(cue, m); }) && m.known, "no answer for a sheet's track");
        CHECK(q.find(bad, m) && !m.known, "junk was measured");
    }
    CHECK(replaygain_load(cue.c_str(), rg.get()) && rg->waveform.sec < 30, "the sheet's track is %u s", rg->waveform.sec);

    /* The whole of what the Tab5 would have written (replaygain.h). */
    const auto record = [&](const fs::path& p) {
        app::Measurer q;
        q.want({p});
        CHECK(until([&] { return q.find(p, m); }) && m.known, "%s", p.c_str());
        CHECK(replaygain_load(p.c_str(), rg.get()), "%s has no sidecar", p.c_str());
    };
    record(cue);
    CHECK(rg->cue_start.present && rg->cue_start.sample && !rg->tags.present, "a sheet's track: its start, and no tags");
    for (const char* n : {"03 mp3-cbr-noxing.mp3", "08 aac-adts.aac", "12 mp3-bigart-noxing.mp3", "05 flac.flac"}) fs::copy_file(files / n, dir / n);
    fs::copy_file(files / "../test_art_files/2a cover.jpg/cover.jpg", dir / "cover.jpg");
    record(dir / "03 mp3-cbr-noxing.mp3");
    CHECK(rg->index.present && rg->index.count == 30 && rg->index.spacing_sec == 2, "an MP3's table: %d", rg->index.count);
    CHECK(rg->format.present && rg->format.sec == 60 && rg->format.sample_rate == 44100 && rg->format.channels == 2 &&
          rg->format.kbps == 192 && std::string(rg->format.codec) == "mp3", "its format");
    CHECK(rg->art.present && !rg->art.has_art && std::string(rg->art.ext) == "cover.jpg", "the folder's cover: '%s'", rg->art.ext);
    record(dir / "08 aac-adts.aac");
    CHECK(rg->index.present && rg->format.sec == 60, "an ADTS file's table, and %u s", rg->format.sec);
    record(dir / "12 mp3-bigart-noxing.mp3");
    CHECK(!rg->art.present && !rg->art.ext[0], "a file's own cover is not written of");
    record(dir / "05 flac.flac");
    CHECK(!rg->index.present && rg->format.kbps == 0, "a FLAC: %u kbps", rg->format.kbps);

    /* Read where the clock is another: whole quarter hours are a zone. */
    {
        const fs::path flac = dir / "05 flac.flac", its = dir / ".05 flac.flac.rgcache";
        const auto date = fs::last_write_time(flac), was = fs::last_write_time(its);
        const auto believed = [&](int sec) {
            fs::last_write_time(flac, date + std::chrono::seconds(sec));
            return replaygain_load(flac.c_str(), rg.get());
        };
        CHECK(believed(5 * 3600) && believed(-12 * 3600 - 2700) && believed(5 * 3600 + 1) && believed(-1), "a zone is not believed");
        CHECK(!believed(7 * 60) && !believed(15 * 3600) && !believed(2) && !believed(86400 * 30), "another file is");
        believed(-5 * 3600);
        record(flac);
        CHECK(fs::last_write_time(its) == was, "it was measured again");
    }
    CHECK(fat_date_added("rw,uid=0,tz=UTC,flush", 300) == 0 && fat_date_added("rw,time_offset=-300", 0) == 18000 &&
          fat_date_added("rw,flush", 300) == 18000 && fat_date_added("", -60) == -3600, "what Linux adds");

    /* Another audio track of a film: what was measured goes, and the text
     * and the choice stay; then it is measured of that one. */
    {
        const fs::path film = dir / "57 mp4-film-tracks.mp4";
        fs::copy_file(files / film.filename(), film);
        record(film);
        CHECK(!rg->audio_track.present && rg->format.sec == 10, "a film: %u s", rg->format.sec);
        CHECK(!replaygain_choose_track(rg.get(), 0, ""), "no choice is a change");
        rg->tags.present = true;
        std::strcpy(rg->tags.title, "A Film");
        CHECK(replaygain_choose_track(rg.get(), 5, "eng") && !replaygain_choose_track(rg.get(), 5, "eng"), "a choice, once");
        replaygain_write(film.c_str(), rg.get());
        CHECK(replaygain_load(film.c_str(), rg.get()) && rg->audio_track.id == 5 && std::string(rg->audio_track.lang) == "eng" &&
              std::string(rg->tags.title) == "A Film", "the choice is not kept");
        CHECK(!rg->loudness.present && !rg->waveform.present && !rg->fade.present && !rg->format.present, "the other track's is");
        record(film);
        CHECK(rg->audio_track.id == 5 && rg->loudness.present && rg->waveform.present, "measured, and the choice lost");
        app::Measurer q;
        q.want({film});
        CHECK(until([&] { return q.find(film, m); }), "no answer");
        q.forget(film);
        CHECK(until([&] { return q.find(film, m); }), "no answer again");
    }

    /* 10023: a save cut short. The sidecar is read if it is whole, wherever the
     * backup got to, and the backup if it is not. */
    {
        const fs::path film = dir / "57 mp4-film-tracks.mp4", its = dir / ".57 mp4-film-tracks.mp4.rgcache", bak = its.string() + ".bak";
        const auto text = [](const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
        const auto put = [](const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; };
        const auto choice = [&]() -> unsigned { return replaygain_load(film.c_str(), rg.get()) ? rg->audio_track.id : 0; };
        const auto choose = [&](unsigned id) {
            replaygain_load(film.c_str(), rg.get());
            replaygain_choose_track(rg.get(), id, "eng");
            return replaygain_write(film.c_str(), rg.get()) == ESP_OK;
        };
        CHECK(choose(3) && choice() == 3 && !fs::exists(bak), "a backup is left");
        const std::string had = text(its);
        CHECK(choose(5) && choice() == 5, "not saved");
        CHECK(text(its).compare(0, had.size(), had) == 0 && text(its).size() > had.size(), "it is not appended");
        /* The two lines, each as if alone. */
        const std::string now = text(its).substr(had.size()), old = had.substr(had.rfind('\n', had.size() - 2) + 1);
        CHECK(now.find('\n') == now.size() - 1 && old.find('\n') == old.size() - 1, "not lines");
        int wrong = 0;
        for (size_t n = 0; n < now.size(); n += 7) {
            put(its, old);                              /* in the backup */
            put(bak, now.substr(0, n));
            wrong += choice() != 3;
            put(its, now.substr(0, n));                 /* in the sidecar */
            put(bak, now);
            /* All but its newline is whole. */
            wrong += choice() != 5;
        }
        CHECK(!wrong, "%d of them lost", wrong);
        /* Only then: not where there is no sidecar, or an old one. */
        fs::remove(its);
        CHECK(choice() == 0, "a deleted sidecar is back");
        put(its, "{\"format_version\":1,\"filesize\":1,\"mtime\":1}\n");
        CHECK(choice() == 0, "the backup of an old one is read");
        /* Lines as they were once appended: the last that is whole. */
        put(its, old + now + now.substr(0, 90));
        CHECK(choice() == 5, "the last whole line is not read");
        put(its, old + now.substr(0, 90));
        CHECK(choice() == 3, "nor the one before a torn one");
        put(its, now.substr(0, 90));
        CHECK(choice() == 5 && choose(3) && choice() == 3 && !fs::exists(bak), "the next save does not end it");
        CHECK(text(its).compare(0, 91, now.substr(0, 90) + "\n") == 0, "after a torn line it does not begin its own");

        /* A choice given up, and nothing else known: the last line has nothing,
         * and is the last all the same. */
        put(its, now);
        std::memset(rg.get(), 0, sizeof *rg);
        CHECK(choice() == 5 && (std::memset(rg.get(), 0, sizeof *rg), replaygain_write(film.c_str(), rg.get())) == ESP_OK &&
              choice() == 0, "the line before an empty one is read");
        put(its, now);

        /* As long as it gets: 64 KB, and then one line. */
        uintmax_t most = 0;
        int again = 0;
        for (int i = 0; i < 400; i++) {
            const auto was_long = fs::file_size(its);
            if (!choose(i % 2 ? 3 : 5) || choice() != (i % 2 ? 3u : 5u) || fs::exists(bak)) { CHECK(false, "save %d", i); break; }
            again += fs::file_size(its) < was_long;
            most = std::max(most, fs::file_size(its));
        }
        CHECK(again >= 1 && most <= 65536 && most > 60000, "started again %d times, at %ju bytes at most", again, most);
        /* The one line is far from the end: what follows is another file's. */
        std::string far = now;
        while (far.size() < 40000) far += "{\"format_version\":3,\"filesize\":1,\"mtime\":1}\n";
        put(its, far);
        CHECK(choice() == 5, "only the end is read");
        put(its, "RGC1 binary");
        CHECK(choose(5) && text(its).front() == '{', "what is not ours is kept");

        /* And ended for good at any time, over and over. */
        int lost = 0, ends = 0;
        std::string full = old;
        while (full.size() + now.size() < 65000) full += now;
        for (int i = 0; i < 90; i++) {
            fs::remove(bak);
            put(its, i % 3 ? full : now);               /* about to start again, or not */
            const pid_t p = fork();
            if (!p) for (unsigned k = 0;; k++) choose(k % 2 ? 3 : 5);
            std::this_thread::sleep_for(std::chrono::microseconds(300 + i * 97));
            kill(p, SIGKILL);
            waitpid(p, nullptr, 0);
            const unsigned c = choice();
            lost += c != 3 && c != 5;
            ends += fs::exists(bak);
        }
        CHECK(!lost, "%d of 90 lost", lost);
        std::printf("ended 90 times, %d with a backup left\n", ends);

        /* Where the sidecar cannot be written nothing is left behind. */
        fs::remove(its);
        fs::remove(bak);
        fs::create_directory(its);
        CHECK(!choose(5) && !fs::exists(bak), "a backup of nothing");
        fs::remove(its);
    }

    /* Where nothing can be written there is an answer all the same. */
    if (geteuid() != 0) {
        fs::remove(dir / ".1 loud.wav.rgcache");
        fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec);
        app::Measurer q;
        q.want({loud});
        CHECK(until([&] { return q.find(loud, m); }) && m.known, "nothing from a read-only folder");
        fs::permissions(dir, fs::perms::owner_all);
    } else {
        fs::remove(dir / ".1 loud.wav.rgcache");
        fs::create_directory(dir / ".1 loud.wav.rgcache");
        app::Measurer q;
        q.want({loud});
        CHECK(until([&] { return q.find(loud, m); }) && m.known && m.wave.size() > 300, "nothing where it cannot be written");
    }

    /* No longer wanted: ended, and the next begun. */
    const std::string lasting = dir / "3 long.wav", after = dir / "4 after.wav";
    write_tone(lasting, 1800, 0.5, 1);
    write_tone(after, 2, 0.5, 1);
    {
        app::Measurer q;
        q.want({lasting});
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        q.want({after});
        CHECK(until([&] { return q.find(after, m); }), "the next is not begun");
        CHECK(!q.find(lasting, m), "what was left has an answer");
    }
    fs::remove(lasting);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
