/*
 * radio_check.cpp -- stations, from a server of this program's own on
 * 127.0.0.1, through the engine, with no sound card.
 *
 *     radio_check <test_audio_files>
 *
 * Each station is one of the test files, whose left channel's pitch
 * says nothing here: what is compared is how many samples came out
 * against how many the file has, and that they are not silence.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "esp_log.h"
#include "player_engine.h"

using engine::LiveState;
using engine::PlayerEngine;
using engine::PlayState;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

/* ---- a server: a path, and what it does with the socket ---- */

using Handler = std::function<void(int fd, const std::string& request, int nth)>;

static bool say(int fd, const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const ssize_t n = send(fd, s.data() + i, s.size() - i, MSG_NOSIGNAL);
        if (n <= 0) return false;
        i += static_cast<size_t>(n);
    }
    return true;
}

class Server {
public:
    Server() {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t n = sizeof a;
        if (bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(fd_, 16) ||
            getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &n)) { std::perror("server"); std::exit(1); }
        base = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port));
        std::thread([this] {
            for (int c; (c = accept(fd_, nullptr, nullptr)) >= 0;) std::thread([this, c] { serve(c); close(c); }).detach();
        }).detach();
    }
    void on(const std::string& path, Handler h) { std::lock_guard<std::mutex> l(m_); on_[path] = std::move(h); }
    int asked(const std::string& path) { std::lock_guard<std::mutex> l(m_); return count_[path]; }
    std::string base;

private:
    void serve(int c) {
        std::string q;
        char b[2048];
        while (q.find("\r\n\r\n") == std::string::npos) {
            const ssize_t n = recv(c, b, sizeof b, 0);
            if (n <= 0) return;
            q.append(b, static_cast<size_t>(n));
        }
        const std::string path = q.substr(4, q.find(' ', 4) - 4);
        Handler h;
        int nth;
        { std::lock_guard<std::mutex> l(m_); h = on_[path]; nth = count_[path]++; }
        if (h) h(c, q, nth);
        else say(c, "HTTP/1.0 404 Not Found\r\n\r\nno");
    }
    int fd_;
    std::mutex m_;
    std::map<std::string, Handler> on_;
    std::map<std::string, int> count_;
};

static std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    if (s.str().empty()) { std::printf("%s is missing\n", p.c_str()); std::exit(1); }
    return s.str();
}

/* Titles put into a body, as Icecast does. */
static std::string icy(const std::string& body, size_t every, const std::vector<std::string>& titles) {
    std::string out;
    size_t k = 0;
    for (size_t i = 0; i < body.size(); i += every) {
        out += body.substr(i, every);
        if (body.size() - i < every) break;
        std::string m;
        if (k < titles.size()) {
            m = "StreamTitle='" + titles[k++] + "';";
            m.resize((m.size() + 15) / 16 * 16);
        }
        out += static_cast<char>(m.size() / 16);
        out += m;
    }
    return out;
}

/* ---- listening ---- */

struct Heard {
    size_t frames = 0, loud = 0;
    uint32_t rate = 0;
    std::vector<std::string> titles;
    std::vector<double> when;           /* each, in seconds heard */
    std::string station, error;
    uint32_t underruns = 0;
};

/* As fast as it comes, until it stops, `limit` frames, or `ms`. */
static Heard listen_to(PlayerEngine& e, size_t limit, int ms = 20000) {
    Heard h;
    std::vector<int32_t> b(480 * 2);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (h.frames < limit && std::chrono::steady_clock::now() < until) {
        const auto s = e.status();
        if (!s.title.empty() && (h.titles.empty() || h.titles.back() != s.title)) {
            h.titles.push_back(s.title);
            h.when.push_back(h.rate ? double(h.frames) / h.rate : 0);
            if (std::getenv("DEFEATIST_LOG")) std::printf("%.2f %s\n", h.when.back(), s.title.c_str());
        }
        h.station = s.station;
        h.error = s.error;
        h.underruns = s.underruns;
        if (s.state == PlayState::Stopped) break;
        if (!e.wants_output()) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        h.rate = e.wanted_rate();
        const size_t n = e.render(b.data(), 480, h.rate);
        h.frames += n;
        for (size_t i = 0; i < n; i++) h.loud += std::abs(b[i * 2] >> 16) > 100;
    }
    return h;
}

/* As choosing a station does, and until the engine has taken it up. */
static void tune(PlayerEngine& e, const std::string& url, const std::string& name) {
    e.open_station(url, name);
    for (int i = 0; i < 2000; i++) {
        const auto s = e.status();
        if (s.live && (s.path == url || s.error == url)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(false, "%s was not taken up", url.c_str());
}

static void near(const char* what, const Heard& h, double seconds, double slack) {
    const double got = h.rate ? double(h.frames) / h.rate : 0;
    std::printf("%-28s %6.2f s at %u Hz, %d titles%s%s\n", what, got, h.rate, int(h.titles.size()),
                h.error.empty() ? "" : ", ended: ", h.error.empty() ? "" : "gave up");
    CHECK(std::abs(got - seconds) <= slack, "%s: %.2f s heard, %.2f s sent", what, got, seconds);
    CHECK(h.loud > h.frames / 2, "%s: mostly silence", what);
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    compat_log_level = ESP_LOG_NONE;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    const std::string dir = std::string(argv[1]) + "/";
    const std::string mp3 = read_file(dir + "03 mp3-cbr-noxing.mp3"), aac = read_file(dir + "15 aac-adts-cbr.aac"),
                      ogg = read_file(dir + "18 ogg-vorbis-chained.ogg"), opus = read_file(dir + "07 opus.opus"),
                      ts = read_file(dir + "11 ts-aac.ts");
    Server web;
    const std::string ok = "HTTP/1.0 200 OK\r\n", gone = "HTTP/1.0 404 Not Found\r\n\r\n";
    PlayerEngine e;
    const size_t all = SIZE_MAX;

    /* A body that ends is a drop, and 404 after it the end: so each of
     * these is heard whole, once. */
    const auto once = [&](const std::string& path, const std::string& reply) {
        web.on(path, [=](int fd, const std::string&, int nth) { say(fd, nth ? gone : reply); });
    };
    const double mp3_s = 60, aac_s = 60, ts_s = 60;

    {   /* Titles, the station's own name, and a redirect before it. */
        const std::string body = icy(mp3, 16000, {"One", "", "Two - It's"});
        web.on("/go", [&](int fd, const std::string&, int) { say(fd, "HTTP/1.1 302 Found\r\nLocation: /mp3\r\nContent-Length: 0\r\nicy-name: wrong\r\n\r\n"); });
        std::string asked;
        web.on("/mp3", [&, body](int fd, const std::string& q, int nth) {
            if (!nth) asked = q;
            say(fd, nth ? gone : ok + "icy-metaint: 16000\r\nicy-name: The Station\r\nicy-br: 192\r\n\r\n" + body);
        });
        tune(e, web.base + "/go", "List's name");
        const Heard h = listen_to(e, all);
        near("mp3, titles, redirect", h, mp3_s, 0.2);
        CHECK(asked.find("Icy-MetaData: 1") != std::string::npos, "titles were not asked for");
        CHECK(asked.find("User-Agent: DefeatistMusicPlayer/") != std::string::npos, "no name given");
        CHECK(h.station == "The Station", "station \"%s\"", h.station.c_str());
        CHECK(!h.titles.empty() && h.titles.back() == "Two - It's", "title \"%s\"", h.titles.empty() ? "" : h.titles.back().c_str());
        CHECK(h.error == web.base + "/go", "no error after a 404");
        /* 48000 bytes in, at 192 kbit/s; early by what the decoder holds. */
        CHECK(h.when.size() == 2 && h.when[1] > 1.4 && h.when[1] < 2.05, "titles at the wrong time: %.2f", h.when.empty() ? -1 : h.when.back());
        CHECK(e.status().live, "a failed station is no longer one");
    }
    {   /* Shoutcast 1's status line. */
        once("/icy", "ICY 200 OK\r\nicy-name: Old\r\n\r\n" + aac);
        tune(e, web.base + "/icy", "");
        near("aac, ICY 200 OK", listen_to(e, all), aac_s, 0.3);
    }
    {   /* Two songs in one Ogg, each a stream of its own. */
        once("/ogg", ok + "Content-Type: application/ogg\r\n\r\n" + ogg);
        tune(e, web.base + "/ogg", "");
        const Heard h = listen_to(e, all);
        std::printf("%-28s %6.2f s at %u Hz\n", "ogg, chained", double(h.frames) / h.rate, h.rate);
        e.open(dir + "18 ogg-vorbis-chained.ogg");
        size_t file = 0;
        std::vector<int32_t> b(480 * 2);
        for (int i = 0; i < 2000 && e.status().path.find("18 ") != std::string::npos && !e.status().live; i++) {
            if (!e.wants_output()) { usleep(1000); continue; }
            file += e.render(b.data(), 480, e.wanted_rate());
        }
        e.stop();
        CHECK(h.frames > 0 && h.loud > h.frames / 2, "ogg: silence");
        CHECK(h.frames > file, "ogg: %zu frames from the station, %zu from the file's first stream", h.frames, file);
    }
    {
        once("/opus", ok + "\r\n" + opus);
        tune(e, web.base + "/opus", "");
        near("opus", listen_to(e, all), 60, 0.3);
    }
    {   /* Cut at an odd byte; the rest comes from a second connection. */
        const size_t cut = mp3.size() / 2 + 77;
        web.on("/drop", [&, cut](int fd, const std::string&, int nth) {
            say(fd, nth > 1 ? gone : ok + "\r\n" + (nth ? mp3.substr(cut) : mp3.substr(0, cut)));
        });
        tune(e, web.base + "/drop", "");
        near("mp3, dropped once", listen_to(e, all), mp3_s, 0.2);
        CHECK(web.asked("/drop") == 3, "asked %d times", web.asked("/drop"));
    }
    {   /* HLS: a master, then a window that moves on; TS, and bare AAC. */
        for (const bool is_ts : {true, false}) {
            const std::string& whole = is_ts ? ts : aac;
            const std::string p = is_ts ? "/ts" : "/hlsaac";
            constexpr int segments = 8;
            size_t step = whole.size() / segments;
            if (is_ts) step -= step % 188;
            web.on(p + "/a.m3u8", [&, p](int fd, const std::string&, int) {
                say(fd, ok + "Content-Type: application/vnd.apple.mpegurl\r\n\r\n#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS=\"mp4a.40.2\"\nsub/list.m3u8?x=1\n");
            });
            web.on(p + "/sub/list.m3u8?x=1", [=](int fd, const std::string&, int nth) {
                const int first = std::min(nth, segments - 4);
                std::string s = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:" + std::to_string(first) + "\n";
                for (int i = first; i < first + 4; i++) s += "#EXTINF:1.0,Song " + std::to_string(i) + "\n" + std::to_string(i) + ".seg\n";
                if (first == segments - 4) s += "#EXT-X-ENDLIST\n";
                say(fd, ok + "\r\n" + s);
            });
            for (int i = 0; i < segments; i++) once(p + "/sub/" + std::to_string(i) + ".seg", ok + "\r\n" + whole.substr(size_t(i) * step, i == segments - 1 ? std::string::npos : step));
            tune(e, web.base + p + "/a.m3u8", "");
            const Heard h = listen_to(e, all);
            if (h.when.size() == segments - 1) CHECK(std::abs(h.when.back() - 60.0 / segments * (segments - 2)) < 1.5, "hls: the last title at %.2f", h.when.back());
            /* It starts three from the end of a window of four. */
            near(is_ts ? "hls, transport stream" : "hls, aac", h, (is_ts ? ts_s : aac_s) * (segments - 1) / segments, 1.5);
            CHECK(h.error.empty(), "hls: %s", h.error.c_str());
            CHECK(web.asked(p + "/sub/0.seg") == 0 && web.asked(p + "/sub/1.seg") == 1, "hls: wrong segments");
            CHECK(h.titles.size() == segments - 1 && h.titles.back() == "Song 7", "hls: %zu titles", h.titles.size());
        }
    }
    {   /* A slow start, in pieces too small to tell what it is by. */
        web.on("/trickle", [&](int fd, const std::string&, int nth) {
            if (nth) { say(fd, gone); return; }
            bool up = say(fd, ok + "\r\n");
            for (size_t i = 0; up && i < 4000; i += 100) {
                up = say(fd, aac.substr(i, 100));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (up) say(fd, aac.substr(4000));
        });
        tune(e, web.base + "/trickle", "");
        near("aac, a slow start", listen_to(e, all), aac_s, 0.3);
    }
    {   /* Not stations. */
        once("/page", ok + "Content-Type: text/html\r\n\r\n<!DOCTYPE html><html>" + std::string(5000, 'x'));
        web.on("/list", [&](int fd, const std::string&, int) { say(fd, ok + "\r\n#EXTM3U\nhttp://example.com/\n"); });
        for (const std::string p : {"/page", "/list", "/none"}) {
            tune(e, web.base + p, "Bad");
            const Heard h = listen_to(e, all, 5000);
            CHECK(h.frames == 0 && h.error == web.base + p, "%s: %zu frames, error \"%s\"", p.c_str(), h.frames, h.error.c_str());
            CHECK(web.asked(p) == 1, "%s: asked %d times", p.c_str(), web.asked(p));
        }
        tune(e, "http://127.0.0.1:1/", "Nobody");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(e.status().live_state == LiveState::Connecting, "nobody there: not connecting");
    }
    {   /* A station in real time, that stalls: silence until there is enough
         * again, and no more. Then a pause, which lets go of it; and
         * going on, which asks for it anew. */
        std::atomic<bool> stall{false};
        std::atomic<int> open{0};
        web.on("/live", [&](int fd, const std::string&, int) {
            open++;
            bool up = say(fd, ok + "\r\n" + mp3.substr(0, 24000 * 5));
            for (size_t i = 24000 * 5; up; i += 4000) {
                while (stall && up) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); char c; up = recv(fd, &c, 1, MSG_DONTWAIT) != 0; }
                if (up) up = say(fd, mp3.substr(i % (mp3.size() - 4000), 4000));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            open--;
        });
        tune(e, web.base + "/live", "");
        const Heard a = listen_to(e, 44100 * 3);
        CHECK(a.frames >= 44100 * 3 && a.underruns == e.status().underruns, "live: %zu frames", a.frames);
        stall = true;
        const uint32_t before = e.status().underruns;
        const Heard b = listen_to(e, all, 2500);
        CHECK(b.frames > 0 && e.status().underruns > before, "stalled: %u underruns", e.status().underruns - before);
        CHECK(e.status().live_state == LiveState::Buffering && e.status().state == PlayState::Playing, "stalled: not said");
        stall = false;
        CHECK(listen_to(e, 44100 * 3).frames >= 44100 * 3, "did not go on");
        const int asked = web.asked("/live");
        e.set_paused(true);
        for (int i = 0; i < 300 && open; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(open == 0, "paused: still connected");
        CHECK(e.status().state == PlayState::Paused && e.status().live && !e.wants_output(), "paused: wrong state");
        e.next();
        e.seek(3);
        e.set_paused(false);
        CHECK(listen_to(e, 44100).frames >= 44100 && web.asked("/live") == asked + 1, "did not go on after a pause");
        /* And a file straight from a station. */
        e.open(dir + "13 flac-short-3s.flac");
        for (int i = 0; i < 1000 && (e.status().live || !e.wants_output()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(!e.status().live && e.status().path.find("13 flac") != std::string::npos, "a file after a station: %s", e.status().path.c_str());
        CHECK(listen_to(e, 44100).frames >= 44100, "a file after a station is silent");
        for (int i = 0; i < 300 && open; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::printf(s_fail ? "%d FAILED\n" : "radio: ok\n", s_fail);
    return s_fail != 0;
}
