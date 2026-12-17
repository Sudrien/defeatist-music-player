/*
 * defeatist_play.cpp -- the engine and the output from a terminal, for a
 * board with no screen of ours yet.
 *
 *     defeatist_play [-v volume] [-o one|all|shuffle|repeat-one|repeat] <folder, file or station's URL>
 *
 * Space pauses, n and p are next and previous, left and right are 10 s,
 * up and down the volume, o the next output, q the end. Without a
 * terminal it plays the list through and ends. Its log is stderr's:
 * DEFEATIST_LOG=3 for all of it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include "audio_play.h"
#include "esp_log.h"
#include "player_engine.h"

namespace {

volatile sig_atomic_t s_stop;
void on_signal(int) { s_stop = 1; }

int usage(const char* me) {
    std::fprintf(stderr, "usage: %s [-v 0-100] [-o one|all|shuffle|repeat-one|repeat] <folder, file or URL>\n", me);
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--version") {
        std::printf("defeatist_play %s\n", DEFEATIST_VERSION);
        return 0;
    }
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    int volume = 60;
    play_order_t order = PLAY_ORDER_ALL;
    for (int c; (c = getopt(argc, argv, "v:o:")) != -1;) {
        if (c == 'v') {
            volume = std::atoi(optarg);
        } else if (c == 'o') {
            const std::string o = optarg;
            if (o == "one") order = PLAY_ORDER_ONE;
            else if (o == "all") order = PLAY_ORDER_ALL;
            else if (o == "shuffle") order = PLAY_ORDER_SHUFFLE;
            else if (o == "repeat-one") order = PLAY_ORDER_REPEAT_ONE;
            else if (o == "repeat") order = PLAY_ORDER_REPEAT_ALL;
            else return usage(argv[0]);
        } else {
            return usage(argv[0]);
        }
    }
    if (optind != argc - 1) return usage(argv[0]);

    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    const bool tty = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    termios was{};
    if (tty) {
        tcgetattr(STDIN_FILENO, &was);
        termios raw = was;
        raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    }

    engine::PlayerEngine e;
    platform::AudioPlay out(e);
    e.set_volume(volume);
    e.set_order(order);
    const std::string what = argv[optind];
    if (what.rfind("http://", 0) == 0 || what.rfind("https://", 0) == 0) e.open_station(what, what);
    else e.open(what);

    uint32_t track = 0;
    int idle = 0;
    bool paused = false;
    std::string last_out, title;
    while (!s_stop) {
        pollfd p{STDIN_FILENO, POLLIN, 0};
        char k[8] = {};
        if (tty) {
            if (poll(&p, 1, 200) > 0 && read(STDIN_FILENO, k, sizeof k - 1) <= 0) break;
        } else {
            usleep(200 * 1000);
        }
        const engine::PlayerStatus s = e.status();
        if (k[0] == 'q') break;
        if (k[0] == ' ') e.set_paused(!e.paused());
        if (k[0] == 'n') e.next();
        if (k[0] == 'p') e.prev();
        if (k[0] == 'o') {
            const auto o = out.info();
            out.step_output(o.at + 1 < o.outputs ? 1 : -o.at);
        }
        const uint32_t sec = static_cast<uint32_t>(s.pos_ms / 1000);
        if (!std::strcmp(k, "\033[C")) e.seek(sec + 10);
        if (!std::strcmp(k, "\033[D")) e.seek(sec > 10 ? sec - 10 : 0);
        if (!std::strcmp(k, "\033[A")) e.set_volume(e.volume() + 5);
        if (!std::strcmp(k, "\033[B")) e.set_volume(e.volume() - 5);

        const platform::OutputInfo o = out.info();
        const std::string where = std::string(output_kind_name(o.kind)) + (o.name.empty() ? "" : ", " + o.name);
        const char* name = std::strrchr(s.path.c_str(), '/');
        if (s.tracks != track || where != last_out || paused != e.paused()) {
            track = s.tracks;
            last_out = where;
            paused = e.paused();
            std::printf("%s%d/%d %s, %u Hz -> %s%s\n", tty ? "\r\033[K" : "", s.index + 1, s.count,
                        name ? name + 1 : s.path.c_str(), s.rate, where.c_str(), paused ? ", paused" : "");
        }
        if (s.live && s.title != title) {
            title = s.title;
            std::printf("%s%s: %s\n", tty ? "\r\033[K" : "", s.station.c_str(), title.c_str());
        }
        if (tty) {
            std::printf("\r\033[K%s %02u:%02u / %02u:%02u  vol %d%s", e.paused() ? "||" : "> ", sec / 60, sec % 60,
                        s.len_sec / 60, s.len_sec % 60, e.volume(), s.underruns ? "  UNDERRUN" : "");
        }
        std::fflush(stdout);
        /* Stopped twice running, so that a list still loading is not the end. */
        idle = s.state == engine::PlayState::Stopped ? idle + 1 : 0;
        if (!tty && idle > 5) break;
    }
    const engine::PlayerStatus s = e.status();
    if (tty) {
        tcsetattr(STDIN_FILENO, TCSANOW, &was);
        std::printf("\n");
    }
    if (!s.error.empty()) std::printf("would not play: %s\n", s.error.c_str());
    std::printf("%u tracks, %u underruns\n", s.tracks, s.underruns);
    return 0;
}
