/*
 * music_check.cpp -- a music server's lists, songs and refusals, from
 * podcast_check's kind of server on 127.0.0.1; where its songs go; and what
 * is kept of the login.
 *
 *     music_check <test_audio_files> <scratch folder>
 *     music_check <address> <user>            a real one, asked and not changed;
 *                                             the password from DEFEATIST_PASSWORD
 *
 * SPDX-License-Identifier: MIT
 */
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include "check_server.h"
#include "downloads.h"
#include "esp_log.h"
#include "music_source.h"

namespace fs = std::filesystem;
using net::MusicSource;
using State = MusicSource::State;
using What = MusicSource::What;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static MusicSource::Answer ask(MusicSource& s, What what, const app::MusicServer& m, const std::string& about = "") {
    MusicSource::Answer a;
    uint32_t v = 0;
    s.ask(what, m, about);
    for (int i = 0; i < 15000; i++) {
        s.answer(a, v);
        if (a.state != State::Asking) return a;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return a;
}

static int real_one(const char* address, const char* user) {
    const char* p = std::getenv("DEFEATIST_PASSWORD");
    const auto m = app::music_server(address, user, p ? p : "");
    MusicSource s;
    const auto hello = ask(s, What::Hello, m);
    std::printf("%s: %s\n", m.base.c_str(), hello.state == State::Here ? "here" : hello.state == State::Refused ? "refused"
                : hello.state == State::NotOne ? "not a music server" : "no answer");
    if (hello.state != State::Here) return 1;
    const auto artists = ask(s, What::Artists, m), newest = ask(s, What::Newest, m);
    std::printf("%zu artists, %zu of the newest albums\n", artists.artists.size(), newest.albums.size());
    for (size_t i = 0; i < newest.albums.size() && i < 3; i++) {
        std::printf("%s, %s, %d\n", newest.albums[i].name.c_str(), newest.albums[i].artist.c_str(), newest.albums[i].year);
        for (const auto& g : ask(s, What::SongsOf, m, newest.albums[i].id).songs) std::printf("    %4d s  %s\n", g.duration, g.ext.empty() ? "(of a kind not played)" : g.path().c_str());
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    compat_log_level = ESP_LOG_NONE;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    if (!fs::is_directory(argv[1])) return real_one(argv[1], argv[2]);
    const fs::path home = fs::absolute(argv[2]);
    fs::remove_all(home);
    fs::create_directories(home);
    setenv("HOME", home.c_str(), 1);
    unsetenv("XDG_CONFIG_HOME");
    const std::string flac = read_file(std::string(argv[1]) + "/13 flac-short-3s.flac");
    const std::string ok = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/xml\r\n\r\n";
    const auto good = [&](const std::string& in) { return ok + "<subsonic-response status=\"ok\" version=\"1.16.1\">" + in + "</subsonic-response>"; };
    const auto bad = [&](int code) { return ok + "<subsonic-response status=\"failed\"><error code=\"" + std::to_string(code) + "\" message=\"No\"/></subsonic-response>"; };
    Server web;

    /* ---- the login ---- */
    const app::MusicServer m = app::music_server(web.base + "/", "J\xC3\xB6 & co", "s$cret");
    CHECK(m.set() && m.base == web.base && m.salt.size() == 16 && m.token.size() == 32, "\"%s\"", m.base.c_str());
    CHECK(app::music_server(web.base, "a", "s$cret").salt != m.salt, "one salt for all");
    CHECK(!app::music_server("ftp://nas", "a", "b").set() && !app::music_server("nas", "", "b").set(), "no address, or no user");
    CHECK(!app::read_music_server().set(), "one was kept");
    CHECK(app::write_music_server(m), "not written");
    const auto kept = app::read_music_server();
    CHECK(kept.base == m.base && kept.user == m.user && kept.token == m.token && kept.salt == m.salt, "not as it was");
    const fs::path file = home / ".config/defeatist/musicserver";
    CHECK((fs::status(file).permissions() & fs::perms::all) == fs::perms(0600), "it is for all to read");
    CHECK(read_file(file.string()).find("s$cret") == std::string::npos, "the password was kept");

    const std::string tail = "?v=1.13.0&c=Defeatist&t=" + m.token + "&s=" + m.salt + "&u=J%C3%B6%20%26%20co";
    const auto on = [&](const std::string& method, const std::string& more, const std::string& reply) {
        web.on("/rest/" + method + ".view" + tail + more, [reply](int fd, const std::string&, int) { say(fd, reply); });
    };

    /* ---- lists ---- */
    MusicSource s;
    on("ping", "", good(""));
    CHECK(ask(s, What::Hello, m).state == State::Here, "hello");
    on("getArtists", "", good("<artists><index name=\"B\"><artist id=\"1\" name=\"Bj\xC3\xB6rk &amp; Co\"><roles>artist</roles></artist></index>"
                              "<index name=\"C\"><artist id=\"2\" name=\"C\"/></index></artists>"));
    auto a = ask(s, What::Artists, m);
    CHECK(a.state == State::Here && a.artists.size() == 2 && a.artists[0].name == "Bj\xC3\xB6rk & Co" && a.artists[1].id == "2", "%zu artists", a.artists.size());
    const std::string album = "<album id=\"9\" name=\"Stairs\" artist=\"C\" year=\"2001\"><artists id=\"2\" name=\"C\"/></album>";
    on("getArtist", "&id=2", good("<artist id=\"2\" name=\"C\">" + album + "</artist>"));
    a = ask(s, What::AlbumsOf, m, "2");
    CHECK(a.albums.size() == 1 && a.artists.empty() && a.albums[0].year == 2001 && a.albums[0].id == "9", "%zu albums of one", a.albums.size());
    on("getAlbumList2", "&type=newest&size=100", good("<albumList2>" + album + album + "</albumList2>"));
    CHECK(ask(s, What::Newest, m).albums.size() == 2, "the newest");
    on("search3", "&query=a%20b&artistCount=40&albumCount=100&songCount=0", good("<searchResult3><artist id=\"2\" name=\"C\"/>" + album + "</searchResult3>"));
    a = ask(s, What::Search, m, "a b");
    CHECK(a.artists.size() == 1 && a.albums.size() == 1, "found %zu and %zu", a.artists.size(), a.albums.size());

    /* ---- songs, and where they go ---- */
    const auto song = [](const char* id, const char* title, int disc, int track, const char* ext) {
        return std::string("<song id=\"") + id + "\" title=\"" + title + "\" discNumber=\"" + std::to_string(disc) + "\" track=\"" + std::to_string(track) +
               "\" suffix=\"" + ext + "\" duration=\"3\"><artists id=\"1\" name=\"x\"/></song>";
    };
    on("getAlbum", "&id=9", good("<album id=\"9\" name=\"../../etc\" artist=\"...And Dots\">" + song("a/1", "One: &#34;why?&#34;", 1, 1, "flac") + song("b", "Two", 1, 2, "FLAC") +
                                 song("c", "Two", 1, 2, "mp3") + song("d", "Odd", 1, 3, "../sh") + song("e", "Doc", 1, 4, "pdf") + "</album>"));
    a = ask(s, What::SongsOf, m, "9");
    CHECK(a.songs.size() == 5, "%zu songs", a.songs.size());
    if (a.songs.size() != 5) return 1;
    const std::string folder = (home / "Music/_..And Dots/_._.._etc").string();
    CHECK(a.songs[0].path() == folder + "/01 One_ _why__.flac", "\"%s\"", a.songs[0].path().c_str());
    CHECK(a.songs[1].path() == folder + "/02 Two.flac" && a.songs[2].path() == folder + "/02 Two (2).mp3", "\"%s\", \"%s\"", a.songs[1].path().c_str(), a.songs[2].path().c_str());
    CHECK(a.songs[3].ext.empty() && a.songs[4].ext.empty(), "\"%s\" and \"%s\" are played", a.songs[3].ext.c_str(), a.songs[4].ext.c_str());
    on("getAlbum", "&id=10", good("<album name=\"Two\" artist=\"C\">" + song("a", "A", 1, 1, "mp3") + song("b", "A", 2, 1, "mp3") + song("c", "Z", 2, 0, "mp3") + "</album>"));
    const auto two = ask(s, What::SongsOf, m, "10");
    CHECK(two.songs.size() == 3 && two.songs[0].file == "1-01 A" && two.songs[1].file == "2-01 A" && two.songs[2].file == "Z", "two discs");

    web.on("/rest/download.view" + tail + "&id=a%2F1", [&](int fd, const std::string&, int) {
        say(fd, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: audio/flac\r\nContent-Length: " + std::to_string(flac.size()) + "\r\n\r\n" + flac);
    });
    on("download", "&id=b", bad(70));
    net::Downloads d;
    for (int i = 0; i < 2; i++) d.add(a.songs[static_cast<size_t>(i)].url, a.songs[static_cast<size_t>(i)].folder, a.songs[static_cast<size_t>(i)].file, a.songs[static_cast<size_t>(i)].ext);
    for (int i = 0; i < 2; i++) {
        net::Downloads::Item e;
        for (int k = 0; k < 5000 && !d.take_ended(e); k++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(e.state == (i ? net::Downloads::State::Failed : net::Downloads::State::Done), "song %d: state %d", i, int(e.state));
    }
    CHECK(read_file(a.songs[0].path()) == flac && !fs::exists(a.songs[1].path()), "what is there");
    CHECK(!fs::exists(home / "Music/_..And Dots/.partial"), "something left");

    /* ---- and what goes wrong ---- */
    on("getAlbum", "&id=gone", bad(70));
    CHECK(ask(s, What::SongsOf, m, "gone").state == State::Gone, "gone");
    on("getArtists", "", bad(40));
    CHECK(ask(s, What::Artists, m).state == State::Refused, "refused");
    on("getArtists", "", "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/html\r\n\r\n<!DOCTYPE html><html></html>");
    CHECK(ask(s, What::Artists, m).state == State::NotOne, "a page");
    CHECK(ask(s, What::AlbumsOf, m, "none").state == State::NotOne, "a 404");
    CHECK(ask(s, What::Hello, app::music_server("127.0.0.1:1", "a", "b")).state == State::NoAnswer, "nobody there");
    CHECK(ask(s, What::Hello, {}).state == State::NoAnswer, "no server");
    /* The last one wanted, whatever was asked before it. */
    on("getAlbum", "&id=9", good("<album name=\"A\" artist=\"B\"/>"));
    s.ask(What::Newest, m);
    a = ask(s, What::SongsOf, m, "10");
    CHECK(a.albums.empty() && a.songs.size() == 3, "an answer to another question");

    CHECK(app::forget_music_server() && !app::read_music_server().set(), "not forgotten");
    std::printf(s_fail ? "%d FAILED\n" : "music: ok\n", s_fail);
    return s_fail != 0;
}
