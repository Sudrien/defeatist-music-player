/*
 * mpd_check.cpp -- what src/mpd is of the MPD server: its two volumes, its
 * library of them, who may, and how what is asked gets to the player and back.
 * The verbs themselves are ../m5tab5/tools/mpdcheck.py's, against the app
 * (tools/mpd-test.sh).
 *
 *     mpd_check <test_audio_files> <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <sstream>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include "esp_log.h"
#include "player.h"
#include "playlist.h"
#include "vfs.h"

namespace fs = std::filesystem;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static int s_port;
static mpd::Server* s_server;
static std::string s_added;         /* what the player was told to add, */
static mpdside_state_t s_state{};   /* and what it has been set to */

/* The screen's thread, one time round. */
static void pass() {
    static mpdside_ask_t a;
    while (mpdside_take(&a)) {
        if (a.kind == MPDSIDE_ADD) {
            s_added = a.path;
            mpdside_done(a.seq, fs::exists(a.path) ? MPDSIDE_OK : MPDSIDE_NO_FILE, 77);
        } else if (a.seq) {
            mpdside_done(a.seq, MPDSIDE_GONE, 0);
        }
        if (a.kind == MPDSIDE_VOLUME) s_state.volume = a.value;
        if (a.kind == MPDSIDE_CROSSFADE) s_state.crossfade = a.value;
    }
    mpdside_publish(&s_state);
}

static bool until(const std::function<bool()>& f, int ms = 8000) {
    for (int i = 0; i < ms / 5; i++) {
        if (i % 50 == 0) s_server->look(true);
        pass();
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

class Client {
public:
    Client() {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        const timeval t{0, 200000};
        setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<uint16_t>(s_port));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ok = connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    }
    ~Client() { close(fd_); }
    /* As far as its OK or ACK; "-" if it was closed, "" if nothing comes. */
    std::string answer() {
        std::string in;
        const bool came = until([&] {
            char b[4096];
            const ssize_t n = recv(fd_, b, sizeof b, MSG_DONTWAIT);
            if (n == 0) { in = "-"; return true; }
            if (n > 0) in.append(b, static_cast<size_t>(n));
            const size_t last = in.size() < 2 ? std::string::npos : in.rfind('\n', in.size() - 2);
            const std::string line = last == std::string::npos ? in : in.substr(last + 1);
            return !in.empty() && in.back() == '\n' && (line.rfind("OK", 0) == 0 || line.rfind("ACK", 0) == 0);
        }, wait);
        return came ? in : "";
    }
    std::string say(const std::string& s) {
        if (send(fd_, (s + "\n").c_str(), s.size() + 1, MSG_NOSIGNAL) < 0) {}
        return answer();
    }
    bool ok = false;
    int wait = 5000;

private:
    int fd_;
};

static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

static void volumes(const std::string& home) {
    char b[4096];
    vfs_set_volumes((home + "/Music").c_str(), (home + "/Podcasts").c_str(), "/media/pi/X");
    const std::pair<const char*, std::string> pairs[] = {
        {"/sd/a/b.flac", home + "/Music/a/b.flac"}, {"/sd/Podcasts/S/e.mp3", home + "/Podcasts/S/e.mp3"}, {"/usb/c.mp3", "/media/pi/X/c.mp3"}, {"/sd", home + "/Music"}};
    for (const auto& [v, real] : pairs) {
        CHECK(vfs_to_real(v, b, sizeof b) && real == b, "%s is %s", v, b);
        CHECK(vfs_from_real(real.c_str(), b, sizeof b) && !std::strcmp(v, b), "%s is %s", real.c_str(), b);
    }
    CHECK(vfs_to_real("/sdcard/x", b, sizeof b) && !std::strcmp(b, "/sdcard/x"), "%s", b);
    CHECK(!vfs_from_real("/etc/x", b, sizeof b) && !vfs_from_real((home + "/Musical/x").c_str(), b, sizeof b), "a path that is on neither: %s", b);
    char little[8];
    CHECK(!vfs_to_real("/sd/a/b.flac", little, sizeof little), "cut short");
}

static void who(const fs::path& list) {
    Client c;
    c.wait = 400;
    std::string at;
    CHECK(c.answer().empty(), "greeted before it was allowed");
    char b[64] = "";
    CHECK(mpdside_asking(b, sizeof b) && !std::strcmp(b, "127.0.0.1"), "who asks: %s", b);
    mpdside_answer(true);
    c.wait = 5000;
    CHECK(has(c.answer(), "OK MPD"), "not greeted");
    std::stringstream s;
    s << std::ifstream(list).rdbuf();
    CHECK(s.str() == "127.0.0.1\n" && mpdside_allowed() == 1, "kept: %s", s.str().c_str());
    CHECK(has(Client().answer(), "OK MPD"), "asked again");
}

static void library(const fs::path& home) {
    mpdside_reindex();
    CHECK(until([] { return mpdside_library().tracks == 3 && !mpdside_library().busy; }, 20000), "%d tracks", mpdside_library().tracks);
    Client c;
    c.answer();
    std::string a = c.say("listall sd");
    CHECK(has(a, "file: sd/Album/1.flac\n") && has(a, "file: sd/Podcasts/Show/2026-01-01 One.mp3\n") && has(a, "file: sd/Loose.flac\n") && !has(a, "hidden"), "%s", a.c_str());
    a = c.say("lsinfo sd");
    CHECK(has(a, "directory: sd/Podcasts\n"), "%s", a.c_str());
    a = c.say("listfiles sd");
    CHECK(has(a, "directory: Podcasts\n"), "%s", a.c_str());
    a = c.say("albumart sd/Album/1.flac 0");
    CHECK(has(a, "size: 9\n") && has(a, "\xff\xd8" "picture"), "the cover");
    a = c.say("lsinfo sd/../..");
    CHECK(has(a, "ACK"), "%s", a.c_str());

    a = c.say("addid \"sd/Podcasts/Show/2026-01-01 One.mp3\"");
    CHECK(has(a, "Id: 77\n") && s_added == (home / "Podcasts/Show/2026-01-01 One.mp3").string(), "%s%s", a.c_str(), s_added.c_str());
    CHECK(has(c.say("add sd/none.mp3"), "ACK [50@0]"), "one that is not there");
    CHECK(has(c.say("setvol 31"), "OK") && has(c.say("status"), "volume: 31\n"), "the volume");
    a = c.say("save mine");
    CHECK(has(a, "OK") && fs::exists(home / "Music/Playlists/mine.m3u"), "%s", a.c_str());

    /* Once more: what is new, and no longer what has gone. */
    fs::remove(home / "Music/Loose.flac");
    fs::copy(home / "Music/Album/1.flac", home / "Music/Album/2.flac");
    c.say("update");
    CHECK(until([] { return !mpdside_library().busy; }, 20000), "still at it");
    a = c.say("listall sd");
    CHECK(has(a, "Album/2.flac\n") && !has(a, "Loose"), "%s", a.c_str());
    CHECK(has(c.say("count \"(base 'sd')\""), "songs: 3\n") || has(c.say("count"), "ACK"), "%s", c.say("count \"(base 'sd')\"").c_str());
}

static void leaving(const fs::path& list) {
    Client c;
    c.answer();
    mpdside_forget();
    CHECK(c.answer() == "-", "still there after it was forgotten");
    CHECK(until([] { return mpdside_running(); }), "not up again");
    Client again;
    again.wait = 400;
    CHECK(again.answer().empty() && fs::file_size(list) == 0, "let in after it was forgotten");
    mpdside_answer(false);
    again.wait = 5000;
    CHECK(again.answer() == "-" && Client().answer() == "-", "let in by no");
    s_port++;
    s_server->set(true, s_port);
    CHECK(until([] { Client n; return n.ok; }), "not at the other port");
    s_server->set(false, s_port);
    CHECK(until([] { return !mpdside_running(); }) && !Client().ok, "still there when off");
}

/* `crossfade` sets Settings' Crossfade, to 12 s at most, and `status` says
 * what it is, as MPD does: an xfade line while there is one. */
static void crossfade() {
    Client c;
    CHECK(has(c.answer(), "OK MPD"), "not greeted");
    CHECK(c.say("crossfade 5") == "OK\n", "crossfade 5");
    CHECK(s_state.crossfade == 5, "set to %d", s_state.crossfade);
    CHECK(has(c.say("status"), "\nxfade: 5\n"), "status has no xfade: 5");
    CHECK(c.say("crossfade 30") == "OK\n" && s_state.crossfade == 12, "30 is %d", s_state.crossfade);
    CHECK(c.say("crossfade 0") == "OK\n" && s_state.crossfade == 0, "0 is %d", s_state.crossfade);
    CHECK(!has(c.say("status"), "xfade"), "an xfade line with none");
    CHECK(has(c.say("crossfade x"), "ACK"), "crossfade x taken");
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    compat_log_level = ESP_LOG_NONE;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const fs::path files = argv[1], home = fs::absolute(argv[2]), music = home / "Music";
    fs::remove_all(home);
    fs::create_directories(music / "Album");
    fs::create_directories(music / ".hidden");
    fs::create_directories(home / "Podcasts/Show");
    fs::copy(files / "13 flac-short-3s.flac", music / "Album/1.flac");
    fs::copy(files / "13 flac-short-3s.flac", music / "Loose.flac");
    fs::copy(files / "13 flac-short-3s.flac", music / ".hidden/hidden.flac");
    fs::copy(files / "04 mp3-vbr-xing.mp3", home / "Podcasts/Show/2026-01-01 One.mp3");
    std::ofstream(music / "Album/cover.jpg") << "\xff\xd8" "picture";
    fs::create_directory_symlink(music, music / "Album/round");     /* back to where it is */
    setenv("HOME", home.c_str(), 1);
    unsetenv("XDG_CONFIG_HOME");
    fs::create_directories(home / ".config/defeatist");
    playlist_init();
    s_state.queue_at = -1;
    s_state.order = PLAY_ORDER_ALL;
    s_port = 20000 + static_cast<int>(getpid() % 20000);

    volumes(home.string());
    {
        mpd::Server s;
        s_server = &s;
        s.set(true, s_port);
        CHECK(until([] { return mpdside_running(); }), "not up");
        const fs::path list = home / ".config/defeatist/mpd_addresses";
        who(list);
        library(home);
        crossfade();
        leaving(list);
    }
    fs::remove_all(home);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
