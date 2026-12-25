/*
 * engine_check.cpp -- the playback engine without a sound card: this
 * reads its ring as an output would, and compares samples.
 *
 *     engine_check <test_audio_files> <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "esp_log.h"
#include "mpdqueue.h"
#include "player_engine.h"

namespace fs = std::filesystem;
using engine::PlayerEngine;
using engine::PlayState;
using Pcm = std::vector<int16_t>;       /* stereo */

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void write_wav(const fs::path& p, const int16_t* pcm, size_t frames, uint32_t rate) {
    std::ofstream f(p, std::ios::binary);
    const uint32_t n = static_cast<uint32_t>(frames * 4);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
    f << "RIFF"; u32(n + 36); f << "WAVEfmt "; u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16);
    f << "data"; u32(n);
    f.write(reinterpret_cast<const char*>(pcm), n);
}

/* Every frame different from its neighbours, and from those of another seed. */
static Pcm noise(size_t frames, uint32_t seed) {
    Pcm v(frames * 2);
    for (auto& x : v) { seed = seed * 1664525u + 1013904223u; x = static_cast<int16_t>(seed >> 17) / 2; if (!x) x = 1; }
    return v;
}

static fs::path folder(const fs::path& scratch, const char* name) {
    const fs::path d = scratch / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

/* Wait for the decoder, as a sound card's next period would not. */
template <class F> static bool until(F f) {
    for (int i = 0; i < 5000; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

/* Sound only, from now, at `rate`: up to `frames`, less at an end or a
 * change of rate. `unity`: every sample must be a whole 16-bit one. */
static Pcm take(PlayerEngine& e, size_t frames, uint32_t rate, bool unity = true) {
    Pcm got;
    std::vector<int32_t> b(480 * 2);
    while (got.size() / 2 < frames) {
        if (!until([&] { return e.wants_output() || e.status().state != PlayState::Playing; })) break;
        if (e.wanted_rate() != rate) break;
        const size_t n = e.render(b.data(), std::min<size_t>(480, frames - got.size() / 2), rate);
        for (size_t i = 0; i < n * 2; i++) {
            if (unity && (b[i] & 0xffff)) { CHECK(false, "not a whole sample"); return got; }
            got.push_back(static_cast<int16_t>(b[i] >> 16));
        }
    }
    return got;
}

static void begin(PlayerEngine& e, const fs::path& p) {
    e.open(p.string());
    CHECK(until([&] { return e.wants_output(); }), "nothing to play in %s", p.c_str());
}

static std::string heard(PlayerEngine& e) { return fs::path(e.status().path).filename().string(); }

static Pcm part(const Pcm& v, size_t from, size_t to) {
    return Pcm(v.begin() + static_cast<long>(from * 2), v.begin() + static_cast<long>(to * 2));
}

/* An album cut from one recording comes out as the recording: no sample
 * lost, added or changed at a join, one of them shorter than a decode
 * block. */
static void gapless(const fs::path& scratch) {
    const fs::path d = folder(scratch, "gapless");
    const Pcm all = noise(200000, 1);
    write_wav(d / "1.wav", all.data(), 90001, 44100);
    write_wav(d / "2.wav", all.data() + 90001 * 2, 777, 44100);
    write_wav(d / "3.wav", all.data() + 90778 * 2, 109222, 44100);
    PlayerEngine e;
    begin(e, d);
    /* All of it ahead, as it is after a second of real playing: take() is as
     * fast as it can be, and on a busy machine would overtake the decoder. */
    uint8_t ahead[1];
    CHECK(until([&] { return e.reserve(ahead, 1, 250) == 200000 * 1000 / 44100; }), "it is not all decoded");
    const Pcm got = take(e, 1000000, 44100);
    CHECK(got == all, "%zu frames of %zu, or not the same", got.size() / 2, all.size() / 2);
    const auto s = e.status();
    CHECK(s.tracks == 3 && s.underruns == 0, "%u tracks, %u underruns", s.tracks, s.underruns);
    CHECK(s.state == PlayState::Stopped, "not stopped at the end");
}

/* A lossless codec too, whose decoder is opened again at the join. */
static void gapless_flac(const fs::path& scratch, const fs::path& files) {
    const fs::path d = folder(scratch, "flac");
    fs::copy(files / "13 flac-short-3s.flac", d / "1.flac");
    fs::copy(files / "13 flac-short-3s.flac", d / "2.flac");
    PlayerEngine e;
    begin(e, d);
    const Pcm got = take(e, 1000000, 44100);
    CHECK(got.size() / 2 == 2 * 132300, "%zu frames", got.size() / 2);
    if (got.size() / 2 == 2 * 132300) CHECK(part(got, 0, 132300) == part(got, 132300, 264600), "the second is not the first");
}

/* With a crossfade, the second track's first second is mixed into the
 * first's last, equal power; within one folder, only if asked. */
static void crossfade(const fs::path& scratch) {
    const fs::path d = folder(scratch, "crossfade");
    fs::create_directories(d / "a");
    fs::create_directories(d / "b");
    const Pcm a(3 * 44100 * 2, 8000), b(3 * 44100 * 2, 4000);
    write_wav(d / "a" / "1.wav", a.data(), 3 * 44100, 44100);
    write_wav(d / "a" / "2.wav", b.data(), 3 * 44100, 44100);
    write_wav(d / "b" / "3.wav", b.data(), 3 * 44100, 44100);
    const auto run = [&](const fs::path& second, bool album) {
        PlayerEngine e;
        e.set_crossfade(1);
        e.set_crossfade_album(album);
        e.open_list({(d / "a" / "1.wav").string(), second.string()}, 0);
        uint8_t ahead[1];
        until([&] { return e.reserve(ahead, 1, 250) >= 5000; });
        until([&] { return e.status().state != PlayState::Playing || e.status().ahead.size(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const Pcm got = take(e, 1000000, 44100, false);
        CHECK(e.status().underruns == 0, "%u underruns", e.status().underruns);
        return got;
    };
    Pcm got = run(d / "b" / "3.wav", false);
    CHECK(got.size() / 2 == 5 * 44100, "%zu frames, not 5 s", got.size() / 2);
    if (got.size() / 2 == 5 * 44100) {
        CHECK(got[0] == 8000 && got[2 * 44100 * 2 - 2] == 8000, "the first is not itself before the mix");
        const int mid = got[static_cast<size_t>(2.5 * 44100) * 2];
        CHECK(std::abs(mid - 8485) < 20, "%d in the middle, not 8485", mid);
        CHECK(got.back() == 4000 && got[3 * 44100 * 2] == 4000, "the second is not itself after the mix");
    }
    got = run(d / "a" / "2.wav", false);
    CHECK(got.size() / 2 == 6 * 44100, "%zu frames: an album was crossfaded", got.size() / 2);
    got = run(d / "a" / "2.wav", true);
    CHECK(got.size() / 2 == 5 * 44100, "%zu frames: Same album was not", got.size() / 2);
}

/* With ReplayGain off, the louder of two measured tracks is brought down to
 * the other for the overlap, and only then; on, or one not measured,
 * neither is touched. */
static void crossfade_levels(const fs::path& scratch) {
    const fs::path d = folder(scratch, "crossfade_levels");
    fs::create_directories(d / "a");
    fs::create_directories(d / "b");
    const Pcm a(3 * 44100 * 2, 8000), b(3 * 44100 * 2, 8000);
    write_wav(d / "a" / "1.wav", a.data(), 3 * 44100, 44100);
    write_wav(d / "b" / "2.wav", b.data(), 3 * 44100, 44100);
    const auto run = [&](bool rg, bool measured, float db_a, float db_b) {
        PlayerEngine e;
        e.set_crossfade(1);
        e.set_replaygain(rg);
        if (measured) {
            e.set_track_gain((d / "a" / "1.wav").string(), db_a);
            e.set_track_gain((d / "b" / "2.wav").string(), db_b);
        }
        e.open_list({(d / "a" / "1.wav").string(), (d / "b" / "2.wav").string()}, 0);
        until([&] { return !e.status().ahead.empty(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return take(e, 1000000, 44100, false);
    };
    const size_t mid = static_cast<size_t>(2.5 * 44100) * 2, after = 3 * 44100 * 2;
    /* b 4 dB louder than a: b down 4 dB in the mix, itself after. */
    Pcm got = run(false, true, -2, -6);
    CHECK(got.size() / 2 == 5 * 44100, "%zu frames", got.size() / 2);
    if (got.size() / 2 == 5 * 44100) {
        const double want = 8000 * 0.7071 * (1 + std::pow(10, -4 / 20.0));
        CHECK(std::abs(got[mid] - want) < 20, "%d in the middle, not %.0f", got[mid], want);
        CHECK(got[after] == 8000 && got[2 * 44100 * 2 - 2] == 8000, "a trim outside the mix");
    }
    /* a 10 dB louder: a down by 6 at most. */
    got = run(false, true, -10, 0);
    if (got.size() / 2 == 5 * 44100) {
        const double want = 8000 * 0.7071 * (1 + std::pow(10, -6 / 20.0));
        CHECK(std::abs(got[mid] - want) < 20, "%d in the middle, not %.0f", got[mid], want);
    }
    got = run(false, false, 0, 0);
    if (got.size() / 2 == 5 * 44100) CHECK(std::abs(got[mid] - 11314) < 20, "%d: unmeasured, and trimmed", got[mid]);
}

/* Across a change of rate, down over half the crossfade and up over the
 * other, nothing lost and nothing mixed. */
static void crossfade_rates(const fs::path& scratch) {
    const fs::path d = folder(scratch, "crossfade_rates");
    fs::create_directories(d / "a");
    fs::create_directories(d / "b");
    const Pcm a(3 * 44100 * 2, 8000), b(3 * 48000 * 2, 4000);
    write_wav(d / "a" / "1.wav", a.data(), 3 * 44100, 44100);
    write_wav(d / "b" / "2.wav", b.data(), 3 * 48000, 48000);
    PlayerEngine e;
    e.set_crossfade(2);
    e.open_list({(d / "a" / "1.wav").string(), (d / "b" / "2.wav").string()}, 0);
    until([&] { return !e.status().ahead.empty(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const Pcm one = take(e, 1000000, 44100, false);
    CHECK(one.size() / 2 == 3 * 44100, "%zu frames of the first", one.size() / 2);
    if (one.size() / 2 == 3 * 44100) {
        CHECK(one[2 * 44100 * 2 - 2] == 8000, "down too soon");
        CHECK(std::abs(one[static_cast<size_t>(2.5 * 44100) * 2] - 4000) < 10, "%d halfway down", one[static_cast<size_t>(2.5 * 44100) * 2]);
        CHECK(std::abs(one.back()) < 10, "%d at its end", one.back());
    }
    const Pcm two = take(e, 1000000, 48000, false);
    CHECK(two.size() / 2 == 3 * 48000, "%zu frames of the second", two.size() / 2);
    if (two.size() / 2 == 3 * 48000) {
        CHECK(std::abs(two[0]) < 10, "%d at its start", two[0]);
        CHECK(std::abs(two[24000 * 2] - 2000) < 10, "%d halfway up", two[24000 * 2]);
        CHECK(two[48000 * 2] == 4000 && two.back() == 4000, "not itself after");
    }
}

/* A track at another rate waits for the output to come round to it. */
static void rates(const fs::path& scratch) {
    const fs::path d = folder(scratch, "rates");
    const Pcm a = noise(30000, 2), b = noise(40000, 3);
    write_wav(d / "1.wav", a.data(), 30000, 44100);
    write_wav(d / "2.wav", b.data(), 40000, 48000);
    PlayerEngine e;
    begin(e, d);
    CHECK(take(e, 1000000, 44100) == a, "the first is not as written");
    CHECK(until([&] { return e.wanted_rate() == 48000; }), "48000 is not asked for, but %u", e.wanted_rate());
    std::vector<int32_t> x(960, 7);
    CHECK(e.render(x.data(), 480, 44100) == 0 && x[0] == 0 && x[959] == 0, "sound at the wrong rate");
    CHECK(take(e, 1000000, 48000) == b, "the second is not as written");
}

/* A pause loses nothing but the ramps' loudness, and holds still. */
static void pausing(const fs::path& scratch) {
    const fs::path d = folder(scratch, "pause");
    const Pcm a = noise(100000, 4);
    write_wav(d / "1.wav", a.data(), 100000, 44100);
    PlayerEngine e;
    begin(e, d);
    take(e, 10000, 44100);
    e.set_paused(true);
    std::vector<int32_t> x(4410 * 2);
    const size_t ramp = e.render(x.data(), 4410, 44100);
    CHECK(ramp > 100 && ramp < 300, "%zu frames of ramp", ramp);
    const uint64_t at = e.status().pos_ms;
    CHECK(e.render(x.data(), 4410, 44100) == 0, "sound while paused");
    CHECK(e.status().pos_ms == at && e.status().state == PlayState::Paused, "the position moves while paused");
    CHECK(!e.wants_output(), "an output is wanted while paused");
    e.set_paused(false);
    const Pcm up = take(e, 1000, 44100, false);
    CHECK(up.size() == 2000 && std::abs(up[0]) < std::abs(a[(10000 + ramp) * 2]) / 50 + 2, "it starts again at full");
    const Pcm rest = take(e, 1000000, 44100);
    const size_t from = 100000 - rest.size() / 2;
    CHECK(from >= 11000 && from <= 11400 && rest == part(a, from, 100000), "what follows the pause is not the rest");
    (void)up;
}

static double hz(const Pcm& v, uint32_t rate) {
    int n = -1;
    size_t first = 0, last = 0;
    bool low = false;
    for (size_t i = 0; i < v.size() / 2; i++) {
        if (v[i * 2] < -330) low = true;
        if (v[i * 2] > 330 && low) { low = false; if (n++ < 0) first = i; last = i; }
    }
    return n > 0 ? double(n) * rate / double(last - first) : 0;
}
static double tone(double sec) { return 220 * std::pow(2, std::floor(sec) / 24); }

/* Seeks: the place, the clock, and no click at the jump. */
static void seeking(const fs::path& scratch, const fs::path& files) {
    const fs::path d = folder(scratch, "seek");
    fs::copy(files / "05 flac.flac", d / "1.flac");
    fs::copy(files / "06 ogg-vorbis.ogg", d / "2.ogg");
    PlayerEngine e;
    begin(e, d);
    Pcm before = take(e, 44100, 44100);
    for (const uint32_t to : {30u, 10u, 0u, 45u}) {
        /* Jumped from where the tone is loud, so that a bare jump shows. */
        for (int i = 0; i < 400 && std::abs(before[before.size() - 2]) < 6000; i++) before = take(e, 1, 44100, false);
        const int from = before[before.size() - 2];
        CHECK(std::abs(from) >= 6000, "never loud: %d", from);
        e.seek(to);
        CHECK(until([&] { const auto s = e.status(); return s.pos_ms / 1000 + 1 >= to && s.pos_ms / 1000 <= to && e.wants_output(); }),
              "the seek to %u is at %llu ms", to, (unsigned long long)e.status().pos_ms);
        /* The jump itself, 10 ms of it: the file has a step of its own at
         * every whole second, and a seek lands a little before one. */
        const uint64_t left = 1000 - e.status().pos_ms % 1000;
        const Pcm got = take(e, left > 11 ? 441 : 100, 44100, false);
        int step = std::abs(got[0] - from);
        for (size_t i = 1; i < got.size() / 2; i++) step = std::max(step, std::abs(got[i * 2] - got[i * 2 - 2]));
        CHECK(step < 3000, "a step of %d at the seek to %u", step, to);
        const uint64_t ms = e.status().pos_ms;
        take(e, (1300 - ms % 1000) * 441 / 10, 44100, false);
        const double now = double(e.status().pos_ms) / 1000;
        before = take(e, 22050, 44100, false);
        const double f = hz(before, 44100);
        CHECK(std::fabs(f / tone(now) - 1) < 0.012, "at %.2f s it sounds at %.1f Hz, not %.1f", now, f, tone(now));
    }
    /* Near the end the decoder is in the next file; the seek is still in
     * the one that is heard. */
    e.seek(55);
    until([&] { return e.status().pos_ms >= 54000 && e.wants_output(); });
    take(e, 44100, 44100, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    e.seek(20);
    CHECK(until([&] { const auto s = e.status(); return s.pos_ms < 21000 && e.wants_output(); }), "no seek back");
    CHECK(heard(e) == "1.flac", "the seek went to %s", heard(e).c_str());
    const long want = static_cast<long>(120000 - e.status().pos_ms) * 441 / 10;
    const Pcm rest = take(e, 10000000, 44100, false);
    CHECK(heard(e) == "2.ogg" && e.status().tracks == 2, "and then %s, %u tracks", heard(e).c_str(), e.status().tracks);
    /* The place is told in hundredths of a second. */
    CHECK(std::labs(static_cast<long>(rest.size() / 2) - want) < 1000, "%zu frames after it, not %ld", rest.size() / 2, want);
}

static void moving(const fs::path& scratch) {
    const fs::path d = folder(scratch, "moving");
    std::vector<Pcm> t;
    for (int i = 0; i < 4; i++) {
        t.push_back(noise(60000, 10 + static_cast<uint32_t>(i)));
        write_wav(d / (std::to_string(i + 1) + ".wav"), t.back().data(), 60000, 44100);
    }
    PlayerEngine e;
    begin(e, d / "2.wav");
    CHECK(e.status().count == 4, "the file's folder is not the list");
    take(e, 1000, 44100);
    CHECK(heard(e) == "2.wav", "began with %s", heard(e).c_str());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));     /* all four are decoded */

    e.next();
    CHECK(until([&] { return heard(e) == "3.wav"; }), "next went to %s", heard(e).c_str());
    take(e, 1000, 44100, false);
    const Pcm got = take(e, 1000, 44100, false);
    CHECK(got == part(t[2], 1000, 2000), "next does not play 3 from its start");

    e.prev();
    CHECK(until([&] { return e.status().pos_ms == 0; }) && heard(e) == "3.wav", "the first previous is not the start of 3");
    e.prev();
    CHECK(until([&] { return heard(e) == "2.wav"; }), "the second is not 2, but %s", heard(e).c_str());
    e.prev();
    CHECK(until([&] { return heard(e) == "1.wav"; }), "the third is not 1");
    until([&] { return e.wants_output(); });
    take(e, 1000, 44100, false);

    e.set_paused(true);
    std::vector<int32_t> x(4410 * 2);
    e.render(x.data(), 4410, 44100);
    e.play_index(3);
    CHECK(until([&] { return heard(e) == "4.wav"; }) && !e.paused(), "a track chosen while paused does not play");
    until([&] { return e.wants_output(); });
    take(e, 1000, 44100, false);
    e.next();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(heard(e) == "4.wav" && e.status().state == PlayState::Playing, "next at the end does something");

    e.set_paused(true);
    e.render(x.data(), 4410, 44100);
    e.play_index(0);
    until([&] { return heard(e) == "1.wav" && e.wants_output(); });
    e.set_paused(true);
    e.render(x.data(), 4410, 44100);
    e.next();
    CHECK(until([&] { return heard(e) == "2.wav"; }) && e.paused(), "next while paused plays, or does not move");
    CHECK(e.render(x.data(), 4410, 44100) == 0, "sound after next while paused");

    e.stop();
    CHECK(until([&] { return e.status().state == PlayState::Stopped; }), "stop does not");
}

static void orders(const fs::path& scratch) {
    const fs::path d = folder(scratch, "orders");
    const Pcm a = noise(5000, 20), b = noise(5000, 21);
    write_wav(d / "1.wav", a.data(), 5000, 44100);
    write_wav(d / "2.wav", b.data(), 5000, 44100);
    {
        PlayerEngine e;
        e.set_order(PLAY_ORDER_ONE);
        begin(e, d);
        CHECK(take(e, 1000000, 44100) == a, "ONE is not the one");
    }
    {
        PlayerEngine e;
        e.set_order(PLAY_ORDER_REPEAT_ONE);
        begin(e, d);
        const Pcm got = take(e, 15000, 44100);
        CHECK(part(got, 10000, 15000) == a && e.status().tracks >= 3, "REPEAT_ONE does not");
    }
    {
        PlayerEngine e;
        e.set_order(PLAY_ORDER_REPEAT_ALL);
        begin(e, d);
        const Pcm got = take(e, 15000, 44100);
        CHECK(part(got, 5000, 10000) == b && part(got, 10000, 15000) == a, "REPEAT_ALL does not");
    }
}

/* Files that are not what they say are passed over, and a folder of
 * nothing else ends rather than going round for ever. */
static void broken(const fs::path& scratch) {
    const fs::path d = folder(scratch, "broken");
    const Pcm a = noise(5000, 30), b = noise(5000, 31);
    write_wav(d / "1.wav", a.data(), 5000, 44100);
    std::ofstream(d / "2.flac") << "not a flac at all, and longer than a header would be, for certain";
    write_wav(d / "3.wav", b.data(), 5000, 44100);
    {
        PlayerEngine e;
        begin(e, d);
        Pcm want = a;
        want.insert(want.end(), b.begin(), b.end());
        CHECK(take(e, 1000000, 44100) == want, "what is around the broken file is not played whole");
        CHECK(fs::path(e.status().error).filename() == "2.flac", "it is not named, but \"%s\"", e.status().error.c_str());
    }
    fs::remove(d / "1.wav");
    fs::remove(d / "3.wav");
    PlayerEngine e;
    e.set_order(PLAY_ORDER_REPEAT_ALL);
    e.open(d.string());
    until([&] { return !e.status().error.empty(); });
    CHECK(until([&] { return e.status().state == PlayState::Stopped; }), "a folder of broken files does not end");
    std::ofstream(d / "2.flac") << "junk";
    PlayerEngine f;
    f.open((d / "2.flac").string());
    CHECK(until([&] { return !f.status().error.empty() && f.status().state == PlayState::Stopped; }), "a file with nothing in it is not named");
    e.open((d / "nowhere").string());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(e.status().state == PlayState::Stopped, "a path that is not there plays");
}

static void volume(const fs::path& scratch) {
    const fs::path d = folder(scratch, "volume");
    Pcm a(40000 * 2, 10000);
    write_wav(d / "1.wav", a.data(), 40000, 44100);
    PlayerEngine e;
    e.set_volume(60);
    begin(e, d);
    std::vector<int32_t> x(2000);
    e.render(x.data(), 1000, 44100);
    const double want = 10000 * 65536.0 * std::pow(10, -1);
    CHECK(e.take_peak() == 10000 && e.take_peak() == 0, "the peak is not the file's, or stays");
    CHECK(std::fabs(x[0] / want - 1) < 1e-6, "60 is not -20 dB from the first sample: %d", x[0]);
    uint8_t ahead[8];
    until([&] { return e.reserve(ahead, 8, 250) == 39000 * 1000 / 44100; });
    CHECK(e.reserve(ahead, 8, 250) == 884 && ahead[0] == 10000 >> 7 && ahead[3] == 10000 >> 7 && ahead[4] == 0, "what is ahead: %d ms, %d %d %d", e.reserve(ahead, 8, 250), ahead[0], ahead[3], ahead[4]);
    e.set_volume(0);
    e.render(x.data(), 1000, 44100);
    CHECK(x[1999] == 0, "0 is not silence");
    e.set_volume(100);
    e.render(x.data(), 1000, 44100);
    CHECK(x[1999] == 10000 * 65536, "100 is not the file's own");
}

/* The list edited while it plays, with the next track decoded already: what
 * is heard goes on sample for sample, and the list as it is now after it. */
static void edits(const fs::path& scratch) {
    const fs::path d = folder(scratch, "edits");
    constexpr size_t n = 30000;
    Pcm t[5];
    for (int i = 0; i < 5; i++) {
        t[i] = noise(n, static_cast<uint32_t>(50 + i));
        write_wav(d / (std::string(1, static_cast<char>('a' + i)) + ".wav"), t[i].data(), n, 44100);
    }
    const auto id = [](const char* name) {
        playlist_lock();
        uint32_t r = 0;
        for (int i = 0; i < mpdq_count(); i++) if (fs::path(mpdq_path(i)).stem() == name) r = mpdq_id(i);
        playlist_unlock();
        return r;
    };
    const auto version = [] { playlist_lock(); const uint32_t v = mpdq_version(); playlist_unlock(); return v; };
    using Edit = PlayerEngine::Edit;
    const auto join = [](std::initializer_list<Pcm> v) { Pcm r; for (const auto& p : v) r.insert(r.end(), p.begin(), p.end()); return r; };
    uint8_t ahead[1];
    /* a, part heard and everything decoded; then each change, and the rest. */
    const auto run = [&](const char* what, play_order_t order, const std::function<void(PlayerEngine&)>& change, int changes, const Pcm& want, int index) {
        PlayerEngine e;
        e.set_order(order);
        begin(e, d / "a.wav");
        const int whole = static_cast<int>((order == PLAY_ORDER_ONE ? n : n * 5) * 1000 / 44100);
        CHECK(until([&] { return e.reserve(ahead, 1, 250) == whole; }), "%s: not all decoded", what);
        Pcm got = take(e, 10000, 44100);
        const uint32_t v = version();
        change(e);
        CHECK(until([&] { return version() >= v + static_cast<uint32_t>(changes); }), "%s: no change", what);
        CHECK(until([&] { return e.status().index == index; }), "%s: at %d, not %d", what, e.status().index, index);
        CHECK(until([&] { return e.reserve(ahead, 1, 250) == static_cast<int>((want.size() / 2 - 10000) * 1000 / 44100); }), "%s: %d ms ahead", what, e.reserve(ahead, 1, 250));
        const Pcm rest = take(e, 1000000, 44100);
        got.insert(got.end(), rest.begin(), rest.end());
        CHECK(got == want, "%s: %zu frames of %zu, or not the same", what, got.size() / 2, want.size() / 2);
        CHECK(e.status().underruns == 0, "%s: ran dry", what);
    };
    const play_order_t all = PLAY_ORDER_ALL;
    run("remove the next", all, [&](PlayerEngine& e) { e.edit(Edit::Remove, id("b")); }, 1, join({t[0], t[2], t[3], t[4]}), 0);
    run("remove what plays", all, [&](PlayerEngine& e) { e.edit(Edit::Remove, id("a")); }, 1, join({t[0], t[1], t[2], t[3], t[4]}), -1);
    run("and then the next", all, [&](PlayerEngine& e) { const uint32_t a = id("a"), b = id("b"); e.edit(Edit::Remove, a); e.edit(Edit::Remove, b); }, 2,
        join({t[0], t[2], t[3], t[4]}), -1);
    run("and one before that", all, [&](PlayerEngine& e) {
        e.edit(Edit::Remove, id("a"));
        until([&] { return e.reserve(ahead, 1, 250) == static_cast<int>((n * 5 - 10000) * 1000 / 44100) && e.status().index == -1; });
        e.edit(Edit::AddNext, 0, -1, (d / "e.wav").string());
    }, 2, join({t[0], t[4], t[1], t[2], t[3], t[4]}), -1);
    run("add next", all, [&](PlayerEngine& e) { e.edit(Edit::AddNext, 0, -1, (d / "e.wav").string()); }, 1, join({t[0], t[4], t[1], t[2], t[3], t[4]}), 0);
    run("add", all, [&](PlayerEngine& e) { e.edit(Edit::Add, 0, -1, (d / "b.wav").string()); }, 1, join({t[0], t[1], t[2], t[3], t[4], t[1]}), 0);
    run("move", all, [&](PlayerEngine& e) { e.edit(Edit::Move, id("a"), 3); }, 1, join({t[0], t[4]}), 3);
    run("move past the end", all, [&](PlayerEngine& e) { e.edit(Edit::Move, id("b"), 99); }, 1, join({t[0], t[2], t[3], t[4], t[1]}), 0);
    run("clear", all, [&](PlayerEngine& e) { e.edit(Edit::Clear); }, 1, t[0], -1);
    run("no such entry", all, [&](PlayerEngine& e) { e.edit(Edit::Remove, 0xfffffff); }, 0, join({t[0], t[1], t[2], t[3], t[4]}), 0);
    run("one track", PLAY_ORDER_ONE, [&](PlayerEngine& e) { e.edit(Edit::Remove, id("b")); }, 1, t[0], 0);

    PlayerEngine e;
    e.set_order(PLAY_ORDER_SHUFFLE);
    begin(e, d / "a.wav");
    take(e, 1000, 44100);
    const uint32_t v = version();
    e.edit(Edit::Remove, id("c"));
    CHECK(until([&] { return version() != v; }), "shuffle: no change");
    e.set_order(all);
    e.edit(Edit::Play, id("d"));
    CHECK(until([&] { return heard(e) == "d.wav" && e.status().index == 2 && e.wants_output(); }), "play by id: %s", heard(e).c_str());
    e.set_order(PLAY_ORDER_ONE);
    e.edit(Edit::Remove, id("d"));
    e.next();
    CHECK(until([&] { return heard(e) == "e.wav"; }), "next, after what played was taken out: %s", heard(e).c_str());
}

/* Speed and effects: the file itself when all is flat, also after they have
 * been used; a track's length by its speed, and no seam between two. */
static void effects(const fs::path& scratch) {
    using engine::Effects;
    const fs::path d = folder(scratch, "effects");
    constexpr size_t n = 100000;
    Pcm a(n * 2);
    for (size_t i = 0; i < n * 2; i++) a[i] = static_cast<int16_t>(8000 * std::sin(static_cast<double>(i / 2) * 0.02));
    write_wav(d / "1.wav", a.data(), n / 2, 44100);
    write_wav(d / "2.wav", a.data() + n, n / 2, 44100);
    uint8_t ahead[1];
    const auto ready = [&](PlayerEngine& e) { CHECK(until([&] { return e.reserve(ahead, 1, 250) == static_cast<int>(n * 1000 / 44100); }), "not all decoded"); };
    {
        PlayerEngine e;
        e.effects().set_speed(2, 1);        /* a 33 at 45 */
        begin(e, d);
        ready(e);
        const Pcm got = take(e, 1000000, 44100);
        const double want = n / 1.35;
        CHECK(std::abs(static_cast<double>(got.size() / 2) - want) < 5, "%zu frames, not %.0f", got.size() / 2, want);
        int jump = 0;
        for (size_t i = 2000; i + 2 < got.size(); i += 2) jump = std::max(jump, std::abs(got[i + 2] - got[i]));
        CHECK(jump < 8000 * 0.02 * 1.35 + 3, "a step of %d", jump);
        CHECK(e.status().tracks == 2, "%u tracks", e.status().tracks);
    }
    {
        PlayerEngine e;                     /* and back at 1, in the middle */
        begin(e, d);
        ready(e);
        take(e, 4800, 44100);
        e.effects().set_speed(0, 3);
        take(e, 4800, 44100);
        CHECK(e.status().pos_ms < 4800 * 1300 / 44100, "at %llu ms", static_cast<unsigned long long>(e.status().pos_ms));
        e.effects().set_speed(1, 1);
        const Pcm got = take(e, 1000000, 44100);
        const size_t at = n - got.size() / 2 - 2;       /* two behind */
        CHECK(got.size() / 2 > n / 2 && part(a, at + 480, n - 2) == part(got, 480, got.size() / 2), "not the file again");
    }
    for (int which = 0; which < Effects::Count; which++) {
        PlayerEngine e;
        begin(e, d / "1.wav");
        ready(e);
        take(e, 4800, 44100);
        CHECK(e.effects().flat(), "not flat");
        e.effects().set(which, which == Effects::Time ? 0 : Effects::steps(which) - 1);
        const Pcm changed = take(e, 24000, 44100, false);
        CHECK((changed != part(a, 4800, 28800)) == (which != Effects::Time), "%d: %s", which, which == Effects::Time ? "heard" : "not heard");
        e.effects().set(which, Effects::kFlat[static_cast<size_t>(which)]);
        if (which == Effects::Wow || which == Effects::Flutter) continue;       /* those take seconds */
        take(e, 4800, 44100, false);
        CHECK(take(e, 24000, 44100) == part(a, 33600, 57600), "%d: not the file again", which);
    }
    PlayerEngine e;                         /* a list that is no folder's */
    e.open_list({(d / "2.wav").string(), (d / "1.wav").string(), (d / "2.wav").string()}, 1);
    CHECK(until([&] { return e.status().count == 3 && e.status().index == 1 && heard(e) == "1.wav"; }), "the list: %d, %s", e.status().index, heard(e).c_str());
}

/* Which second of gen.py's minute the left channel is, by its pitch. */
static double second(const Pcm& v) {
    size_t first = 0, last = 0;
    int cycles = -1;
    bool low = false;
    for (size_t i = 0; i < v.size(); i += 2) {
        if (v[i] < -330) low = true;
        if (v[i] > 330 && low) {
            low = false;
            if (cycles++ < 0) first = i;
            last = i;
        }
    }
    return cycles > 0 ? 24 * std::log2(cycles * 44100.0 / (static_cast<double>(last - first) / 2) / 220) : -1;
}

/* A film's audio tracks: file 57's Japanese is the minute from 0:00, its
 * English from 0:10, its commentary from 0:20. */
static void audio_tracks(const fs::path& scratch, const fs::path& files) {
    const fs::path d = folder(scratch, "tracks"), film = d / "film.mp4";
    fs::copy_file(files / "57 mp4-film-tracks.mp4", film);
    fs::copy_file(files / "13 flac-short-3s.flac", d / "zz.flac");
    const auto at = [](PlayerEngine& e) { return take(e, 44100 * 2 / 5, 44100, false); };
    const auto near = [](double is, double want) { return std::fabs(is - want) < 0.6; };
    {
        PlayerEngine e;
        begin(e, film);
        CHECK(until([&] { return e.status().audio; }), "no choice is offered");
        const auto a = e.status().audio;
        CHECK(a->list.size() == 3 && a->now == 4 && a->chosen == 0, "%zu tracks, %u, %u", a->list.size(), a->now, a->chosen);
        CHECK(near(second(at(e)), 0), "it is not the Japanese");
        take(e, 44100 * 3, 44100, false);
        const uint64_t was = e.status().pos_ms;
        e.set_audio_track("another.mp4", 5);
        e.set_audio_track(film.string(), 2);        /* AC-3: not offered */
        e.set_audio_track(film.string(), 5);
        CHECK(until([&] { return e.settled() && e.wants_output(); }) && e.status().audio->now == 5 && e.status().audio->chosen == 5, "not changed");
        CHECK(e.status().pos_ms <= was && e.status().pos_ms + 1100 > was, "from %u to %u ms", unsigned(was), unsigned(e.status().pos_ms));
        const double from = static_cast<double>(e.status().pos_ms) / 1000;
        take(e, 4410, 44100, false);
        const double is = second(at(e));
        CHECK(near(is, 10 + std::floor(from + 0.2)), "at %.2f s it is %.1f", from, is);
        e.seek(7);
        CHECK(until([&] { return e.settled() && e.status().pos_ms > 6900 && e.wants_output(); }), "no seek");
        take(e, 4410, 44100, false);
        CHECK(near(second(at(e)), 17), "a seek leaves the track");
        take(e, 1000000, 44100, false);
        CHECK(!e.status().audio, "a choice for a file with none");
        e.set_audio_track(film.string(), 3);
        CHECK(until([&] { return e.settled(); }), "not over");
    }
    PlayerEngine e;                     /* another time: kept, and given up */
    begin(e, film);
    CHECK(near(second(at(e)), 10), "it is not kept");
    e.set_audio_track(film.string(), 0);
    CHECK(until([&] { return e.settled() && e.wants_output(); }) && e.status().audio->now == 4 && !e.status().audio->chosen, "not given up");
    fs::remove(d / ".film.mp4.rgcache");
    fs::create_directory(d / ".film.mp4.rgcache");      /* as on a drive that is read-only */
    e.set_audio_track(film.string(), 3);
    CHECK(until([&] { return e.settled() && e.wants_output(); }) && e.status().audio->now == 3, "not where it cannot be written");
    e.open(film.string());
    CHECK(until([&] { return e.settled() && e.wants_output(); }) && e.status().audio && e.status().audio->now == 3, "and not remembered");
}

/* A book's chapters, as the page and its keys have them. */
static void chapters(const fs::path& scratch, const fs::path& files) {
    const fs::path d = folder(scratch, "chapters"), book = d / "book.m4b";
    fs::copy_file(files / "58 m4b-chapters.m4b", book);
    fs::copy_file(files / "13 flac-short-3s.flac", d / "zz.flac");
    PlayerEngine e;
    begin(e, book);
    CHECK(until([&] { return e.status().chapters; }), "no chapters");
    const auto c = e.status().chapters;
    CHECK(c->n == 2 && std::string(c->c[1].title) == "Two", "%d chapters", c->n);
    e.seek(static_cast<uint32_t>(chapters_step(c.get(), 0, 1)));
    CHECK(until([&] { return e.settled() && e.status().pos_ms > 4900 && e.wants_output(); }), "not at the second");
    const auto ms = static_cast<uint32_t>(e.status().pos_ms);
    CHECK(chapters_at(c.get(), ms) == 1 && chapters_step(c.get(), ms, 1) == -1 && chapters_step(c.get(), ms, -1) == 0, "at %u ms", ms);
    take(e, 1000000, 44100, false);
    CHECK(!e.status().chapters, "chapters of a file with none");

    /* An MP3's, which are read from its tag with the decoder already open:
     * it still starts at its start. */
    const fs::path p = folder(scratch, "podcast"), mp3 = p / "episode.mp3";
    fs::copy_file(files / "64 mp3-chapters.mp3", mp3);
    PlayerEngine q;
    begin(q, mp3);
    CHECK(until([&] { return q.status().chapters; }) && q.status().chapters->n == 3, "no chapters in an MP3");
    take(q, 4410, 44100, false);
    const double at = second(take(q, 44100 * 2 / 5, 44100, false));
    CHECK(std::fabs(at) < 0.6, "it starts at %.1f s", at);
    q.seek(8);
    CHECK(until([&] { return q.settled() && q.status().pos_ms > 7900 && q.wants_output(); }), "not at the third");
}

/* 10019: a MIDI file is a file: it plays, is as long as it is, and seeks. */
static void midi(const fs::path& scratch, const fs::path& files) {
    const fs::path mid = folder(scratch, "midi") / "a.mid";
    fs::copy_file(files / "65 midi.mid", mid);
    PlayerEngine e;
    begin(e, mid);
    take(e, 4410, 44100, false);
    const double at = second(take(e, 44100 * 2 / 5, 44100, false));
    CHECK(std::fabs(at) < 0.6, "it starts at %.1f s", at);
    e.seek(8);
    CHECK(until([&] { return e.settled() && e.status().pos_ms > 7900 && e.wants_output(); }), "it does not seek");
    take(e, 8820, 44100, false);
    const double to = second(take(e, 44100 * 2 / 5, 44100, false));
    CHECK(std::fabs(to - 8) < 0.6, "after the seek it is at %.1f s", to);
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    compat_log_level = ESP_LOG_NONE;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const fs::path files = argv[1], scratch = argv[2];
    gapless(scratch);
    gapless_flac(scratch, files);
    crossfade(scratch);
    crossfade_rates(scratch);
    crossfade_levels(scratch);
    rates(scratch);
    pausing(scratch);
    seeking(scratch, files);
    moving(scratch);
    orders(scratch);
    broken(scratch);
    volume(scratch);
    edits(scratch);
    effects(scratch);
    audio_tracks(scratch, files);
    chapters(scratch, files);
    midi(scratch, files);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
