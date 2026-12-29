/*
 * podcast_check.cpp -- feeds, Podcast Index and downloads, from
 * radio_check's kind of server on 127.0.0.1; the folder's files; and an
 * episode gone on with from its middle.
 *
 *     podcast_check <test_audio_files> <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "check_server.h"
#include "downloads.h"
#include "esp_log.h"
#include "http.h"
#include "player_engine.h"
#include "pod_source.h"
#include "podcasts.h"

namespace fs = std::filesystem;
using net::Downloads;
using State = net::PodSource::State;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static net::PodSource::Answer wait_for(net::PodSource& s) {
    net::PodSource::Answer a;
    uint32_t v = 0;
    for (int i = 0; i < 2500; i++) {
        s.answer(a, v);
        if (a.state != State::Asking) return a;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return a;
}

static Downloads::Item ended(Downloads& d) {
    Downloads::Item i;
    for (int k = 0; k < 10000 && !d.take_ended(i); k++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return i;
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    compat_log_level = ESP_LOG_NONE;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    const fs::path home = fs::absolute(argv[2]);
    fs::remove_all(home);
    fs::create_directories(home);
    setenv("HOME", home.c_str(), 1);
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("XDG_STATE_HOME");
    const std::string mp3 = read_file(std::string(argv[1]) + "/03 mp3-cbr-noxing.mp3");
    const std::string ok = "HTTP/1.1 200 OK\r\nConnection: close\r\n";
    Server web;
    setenv("DEFEATIST_PODCASTINDEX", web.base.c_str(), 1);

    /* ---- a feed ---- */
    const std::string feed = "<?xml version=\"1.0\"?><rss><channel><title>Stairs &amp; Landings</title>"
        "<item><title>Two</title><guid>2</guid><pubDate>Wed, 04 Nov 2026 08:00:00 GMT</pubDate>"
        "<enclosure url=\"" + web.base + "/two.mp3?a=1&amp;b=2\" length=\"5\" type=\"audio/mpeg\"/><itunes:duration>1:02:03</itunes:duration></item>"
        "<item><title>One: \"why?\"</title><guid>1</guid><pubDate>Wed, 28 Oct 2026 08:00:00 GMT</pubDate>"
        "<enclosure url=\"" + web.base + "/one\" type=\"audio/mpeg\"/></item></channel></rss>";
    web.on("/feed", [&](int fd, const std::string&, int) { say(fd, ok + "\r\n" + feed); });
    web.on("/page", [&](int fd, const std::string&, int) { say(fd, ok + "\r\n<html><title>No</title></html>"); });
    net::PodSource source;
    app::Show show;
    show.url = web.base + "/feed";
    source.ask_episodes(show, {});
    auto a = wait_for(source);
    CHECK(a.state == State::Here && a.show.title == "Stairs & Landings" && a.episodes.size() == 2, "feed: %zu of \"%s\"", a.episodes.size(), a.show.title.c_str());
    if (a.episodes.size() != 2) return 1;
    CHECK(a.episodes[0].title == "Two" && a.episodes[0].duration == 3723 && a.episodes[0].file == "2026-11-04 Two", "feed: \"%s\"", a.episodes[0].file.c_str());
    CHECK(a.episodes[1].file == "2026-10-28 One_ _why__", "feed: \"%s\"", a.episodes[1].file.c_str());
    show = a.show;
    app::Show bad;
    bad.url = web.base + "/page";
    source.ask_episodes(bad, {});
    CHECK(wait_for(source).state == State::NotAFeed, "a page is a feed");
    bad.url = web.base + "/nothing";
    source.ask_episodes(bad, {});
    CHECK(wait_for(source).state == State::NoAnswer, "a 404 is an answer");

    /* ---- Podcast Index ---- */
    std::string asked;
    web.on("/api/1.0/search/byterm?max=40&q=two%20stairs", [&](int fd, const std::string& q, int) {
        asked = q;
        say(fd, ok + "\r\n{\"status\":\"true\",\"feeds\":[{\"id\":75,\"title\":\"Two Stairs\"},{\"id\":9,\"title\":\"Caf\\u00e9\"}]}");
    });
    web.on("/api/1.0/podcasts/trending?max=40", [&](int fd, const std::string&, int) { say(fd, "HTTP/1.1 401 Unauthorized\r\nConnection: close\r\n\r\n{}"); });
    web.on("/api/1.0/episodes/byfeedid?max=200&id=75", [&](int fd, const std::string&, int) {
        say(fd, ok + "\r\n{\"status\":\"true\",\"items\":[{\"id\":1,\"title\":\"E\",\"enclosureUrl\":\"" + web.base + "/e\",\"duration\":60,\"datePublished\":1700000000}]}");
    });
    const app::IndexKey key{"ABC", "s$cret^"};
    source.ask_search("two stairs", key);
    a = wait_for(source);
    CHECK(a.state == State::Here && a.shows.size() == 2 && a.shows[0].id == 75 && a.shows[1].title == "Café", "search: %zu", a.shows.size());
    CHECK(asked.find("X-Auth-Key: ABC\r\n") != std::string::npos && asked.find("X-Auth-Date: ") != std::string::npos &&
          asked.find("Authorization: ") != std::string::npos && asked.find("s$cret") == std::string::npos, "search: not signed, or the secret sent");
    source.ask_popular(key);
    CHECK(wait_for(source).state == State::Refused, "a 401 is not a refusal");
    source.ask_episodes({75, "", "Two Stairs"}, key);
    a = wait_for(source);
    CHECK(a.state == State::Here && a.episodes.size() == 1 && a.episodes[0].file == "2023-11-14 E", "episodes: %zu", a.episodes.size());

    /* ---- kept ---- */
    CHECK(app::keep_show(show) && app::keep_show({75, "", "Two Stairs"}), "not kept");
    auto kept = app::read_shows();
    CHECK(kept.size() == 2 && kept[0].is(show) && kept[1].id == 75 && kept[1].title == "Two Stairs", "%zu kept", kept.size());
    CHECK(read_file((home / "Podcasts/Two Stairs/.podcast").string()) == "feed 75\nTwo Stairs\n", "the link is not the Tab5's");
    CHECK(app::drop_show({75, "", "Two Stairs"}) && !fs::exists(home / "Podcasts/Two Stairs"), "an empty folder left");

    /* ---- downloads ---- */
    Downloads d;
    const std::string folder = app::show_folder(show);
    const auto whole = [&](const Downloads::Item& i, const char* what) {
        CHECK(i.state == Downloads::State::Done, "%s: state %d", what, int(i.state));
        if (i.state == Downloads::State::Done) CHECK(read_file(i.path) == mp3, "%s: not the same bytes", what);
        CHECK(!fs::exists(home / "Podcasts/.partial"), "%s: something left", what);
    };
    const std::string sized = "Content-Type: audio/mpeg\r\nContent-Length: " + std::to_string(mp3.size()) + "\r\n";
    web.on("/two.mp3?a=1&b=2", [&](int fd, const std::string&, int) { say(fd, "HTTP/1.1 302 Found\r\nLocation: /far\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); });
    web.on("/far", [&](int fd, const std::string&, int) { say(fd, ok + sized + "\r\n" + mp3); });
    d.add(web.base + "/two.mp3?a=1&b=2", folder, "2026-11-04 Two");
    auto i = ended(d);
    whole(i, "redirect");
    CHECK(i.path == folder + "/2026-11-04 Two.mp3", "\"%s\"", i.path.c_str());

    /* Cut; then the rest of it, and only that. */
    std::string again;
    web.on("/cut", [&](int fd, const std::string& q, int nth) {
        if (!nth) { say(fd, ok + sized + "ETag: \"x\"\r\n\r\n" + mp3.substr(0, 500001)); return; }
        again = q;
        say(fd, "HTTP/1.1 206 Partial Content\r\nConnection: close\r\nContent-Type: audio/mpeg\r\nETag: \"x\"\r\nContent-Range: bytes 500001-" + std::to_string(mp3.size() - 1) + "/" +
                std::to_string(mp3.size()) + "\r\nContent-Length: " + std::to_string(mp3.size() - 500001) + "\r\n\r\n" + mp3.substr(500001));
    });
    d.add(web.base + "/cut", folder, "cut");
    whole(ended(d), "cut");
    CHECK(again.find("Range: bytes=500001-") != std::string::npos && again.find("If-Range: \"x\"") != std::string::npos, "cut: begun again");

    /* Cut, and then another file: all of that one. */
    web.on("/changed", [&](int fd, const std::string&, int nth) {
        if (!nth) say(fd, ok + sized + "ETag: \"x\"\r\n\r\n" + std::string(500001, 'x'));
        else say(fd, ok + sized + "ETag: \"y\"\r\n\r\n" + mp3);
    });
    d.add(web.base + "/changed", folder, "changed");
    whole(ended(d), "changed");
    /* Cut, with nothing to know it by. */
    web.on("/unnamed", [&](int fd, const std::string& q, int nth) {
        CHECK(q.find("Range:") == std::string::npos, "unnamed: a range was asked for");
        say(fd, ok + sized + "\r\n" + (nth ? mp3 : std::string(500001, 'x')));
    });
    d.add(web.base + "/unnamed", folder, "unnamed");
    whole(ended(d), "unnamed");

    web.on("/login", [&](int fd, const std::string&, int) { say(fd, ok + "Content-Type: text/html\r\n\r\n<html>"); });
    for (const char* p : {"/login", "/gone"}) {
        d.add(web.base + p, folder, "no");
        CHECK(ended(d).state == Downloads::State::Failed && web.asked(p) == 1, "%s: not given up at once", p);
        d.cancel(web.base + p);
    }
    /* A server's words for what went wrong, sent as if they were the file. */
    web.on("/words?t=1", [&](int fd, const std::string&, int) { say(fd, ok + "Content-Type: application/xml\r\n\r\n<subsonic-response status=\"failed\"/>"); });
    d.add(web.base + "/words?t=1", folder, "no", "flac");
    CHECK(ended(d).state == Downloads::State::Failed && web.asked("/words?t=1") == 1 && !fs::exists(folder + "/no.flac"), "an error was kept as a file");
    d.cancel(web.base + "/words?t=1");
    /* A kind podpath.h does not know, by the caller's word for it. */
    web.on("/id?t=1", [&](int fd, const std::string&, int) { say(fd, ok + "Content-Type: application/octet-stream\r\nContent-Length: " + std::to_string(mp3.size()) + "\r\n\r\n" + mp3); });
    d.add(web.base + "/id?t=1", (home / "Music/A").string(), "1", "ape");
    i = ended(d);
    CHECK(i.state == Downloads::State::Done && i.path == (home / "Music/A/1.ape").string(), "\"%s\"", i.path.c_str());
    CHECK(net::shown("http://a/b?t=1") == "http://a/b" && net::shown("http://a/b") == "http://a/b", "shown");
    /* Stopped halfway, and the one behind it goes on. */
    web.on("/slow", [&](int fd, const std::string&, int) {
        say(fd, ok + sized + "\r\n" + mp3.substr(0, mp3.size() / 2));
        char c;
        while (recv(fd, &c, 1, 0) > 0) {}
    });
    d.add(web.base + "/slow", folder, "slow");
    d.add(web.base + "/far", folder, "far");
    for (int k = 0; k < 2000 && d.look(web.base + "/slow").percent < 45; k++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(d.look(web.base + "/slow").percent >= 45 && d.look(web.base + "/far").state == Downloads::State::Waiting, "slow: %d%%", d.look(web.base + "/slow").percent);
    d.cancel(web.base + "/slow");
    i = ended(d);
    whole(i, "after a stop");
    CHECK(i.file == "far" && !fs::exists(folder + "/slow.mp3"), "\"%s\" came", i.file.c_str());
    CHECK(app::read_episodes(show).size() == 5, "%zu episodes there", app::read_episodes(show).size());
    CHECK(app::drop_show(show) && fs::exists(folder + "/far.mp3") && app::read_shows().empty(), "dropping it took its episodes");

    /* ---- the place in one, and going on from it ---- */
    const std::string far = folder + "/far.mp3";
    {
        app::Positions p;
        p.note(far, 31500, 60);
        p.note("/elsewhere/x.mp3", 31500, 60);
        p.note(far, 100, 60);
    }
    {
        app::Positions p;
        CHECK(p.of(far) == 31 && p.of("/elsewhere/x.mp3") == 0, "left at %u", p.of(far));
        engine::PlayerEngine e;
        e.open(far, p.of(far));
        for (int k = 0; k < 2000 && !e.wants_output(); k++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto at = e.status();
        CHECK(at.pos_ms >= 30000 && at.pos_ms <= 31500, "gone on with at %llu ms", static_cast<unsigned long long>(at.pos_ms));
        p.note(far, 45000, 60);
        CHECK(p.of(far) == 0, "an episode heard is not over");
    }

    /* ---- the key ---- */
    CHECK(app::write_index_key(key) && app::read_index_key().secret == key.secret, "the key");
    CHECK((fs::status(home / ".config/defeatist/podcastindex").permissions() & fs::perms::all) == fs::perms(0600), "the key is for all to read");
    std::printf(s_fail ? "%d FAILED\n" : "podcasts: ok\n", s_fail);
    return s_fail != 0;
}
