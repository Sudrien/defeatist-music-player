/* SPDX-License-Identifier: MIT */
#include "music_source.h"

#include <algorithm>
#include <set>

#include "esp_log.h"
#include "http.h"
#include "subsonic.h"

extern "C" {
#include "decoder.h"
}

namespace net {
namespace {

const char* TAG = "music";
/* src: chosen. Navidrome says half a kilobyte of each artist. */
constexpr size_t kMaxBody = 32 * 1024 * 1024;

std::string attr(const subsonic_doc_t& d, const char* name) {
    char b[512];
    subsonic_attr(&d, name, b, sizeof b);
    return b;
}

std::string request(const app::MusicServer& s, const char* method, const char* name, const std::string& value, const char* more) {
    char url[4096];
    return subsonic_url(url, sizeof url, s.base.c_str(), s.user.c_str(), s.token.c_str(), s.salt.c_str(), method, name, value.c_str(), more) ? url : "";
}

/* "flac", if it is that and no more, and the decoder plays it. */
std::string playable(std::string ext) {
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    const bool plain = !ext.empty() && ext.size() < 6 && ext.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") == std::string::npos;
    return plain && decoder_supports(("a." + ext).c_str()) ? ext : "";
}

} // namespace

MusicSource::MusicSource() : thread_([this] { run(); }) {}

MusicSource::~MusicSource() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = stale_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void MusicSource::ask(What what, const app::MusicServer& s, const std::string& about) {
    std::lock_guard<std::mutex> l(m_);
    answer_ = {};
    answer_.state = State::Asking;
    version_++;
    want_ = {what, s, about};
    stale_ = true;
    cv_.notify_all();
}

void MusicSource::answer(Answer& out, uint32_t& version) {
    std::lock_guard<std::mutex> l(m_);
    if (version == version_) return;
    out = answer_;
    version = version_;
}

MusicSource::Answer MusicSource::fetch(const Want& w) {
    Answer a;
    std::string url;
    switch (w.what) {
    case What::Artists:  url = request(w.server, "getArtists", nullptr, "", ""); break;
    case What::AlbumsOf: url = request(w.server, "getArtist", "id", w.about, ""); break;
    case What::Newest:   url = request(w.server, "getAlbumList2", nullptr, "", "&type=newest&size=100"); break;
    case What::Search:   url = request(w.server, "search3", "query", w.about, "&artistCount=40&albumCount=100&songCount=0"); break;
    case What::SongsOf:  url = request(w.server, "getAlbum", "id", w.about, ""); break;
    default:             url = request(w.server, "ping", nullptr, "", ""); break;
    }
    std::string body, error;
    int status = 0;
    if (url.empty() || !get_text(url, kMaxBody, stale_, body, error, {}, &status)) {
        ESP_LOGW(TAG, "%s: %s", shown(url).c_str(), error.c_str());
        a.state = status == 401 || status == 403 ? State::Refused : status == 404 ? State::NotOne : State::NoAnswer;
        return a;
    }
    subsonic_doc_t d;
    switch (subsonic_open(&d, body.data(), body.size())) {
    case SUBSONIC_OK:      break;
    case SUBSONIC_REFUSED: a.state = State::Refused; break;
    case SUBSONIC_GONE:    a.state = State::Gone; break;
    case SUBSONIC_NOT_ONE: a.state = State::NotOne; break;
    default:               a.state = State::NoAnswer; break;
    }
    if (a.state != State::Here) {
        ESP_LOGW(TAG, "%s: refused, or no answer to it", shown(url).c_str());
        return a;
    }

    std::string artist, album;
    struct Place { int disc, track; };
    std::vector<Place> places;
    while (subsonic_next(&d)) {
        const auto is = [&](const char* name, const char* in) { return subsonic_is(d.name, name) && subsonic_is(d.parent, in); };
        if (is("artist", "index") || is("artist", "searchResult3")) {
            a.artists.push_back({attr(d, "id"), attr(d, "name")});
        } else if (is("album", "artist") || is("album", "albumList2") || is("album", "searchResult3")) {
            a.albums.push_back({attr(d, "id"), attr(d, "name"), attr(d, "artist"), subsonic_number(&d, "year")});
        } else if (is("album", "subsonic-response")) {
            artist = attr(d, "artist");
            album = attr(d, "name");
        } else if (is("song", "album")) {
            Song s;
            s.title = attr(d, "title");
            s.ext = playable(attr(d, "suffix"));
            s.duration = subsonic_number(&d, "duration");
            s.url = request(w.server, "download", "id", attr(d, "id"), "");
            a.songs.push_back(std::move(s));
            places.push_back({subsonic_number(&d, "discNumber"), subsonic_number(&d, "track")});
        }
    }
    /* Their files, no two of one name. */
    const bool discs = std::any_of(places.begin(), places.end(), [&](const Place& p) { return p.disc != places[0].disc; });
    const std::string folder = app::album_folder(artist, album);
    std::set<std::string> names;
    for (size_t i = 0; i < a.songs.size(); i++) {
        const std::string name = app::song_file(places[i].disc, places[i].track, a.songs[i].title, discs);
        std::string file = name;
        for (int n = 2; !names.insert(file).second; n++) file = name + " (" + std::to_string(n) + ")";
        a.songs[i].folder = folder;
        a.songs[i].file = file;
    }
    ESP_LOGI(TAG, "%s: %zu artists, %zu albums, %zu songs", shown(url).c_str(), a.artists.size(), a.albums.size(), a.songs.size());
    return a;
}

void MusicSource::run() {
    std::unique_lock<std::mutex> l(m_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || want_.what != What::Nothing; });
        if (quit_) return;
        const Want w = std::move(want_);
        want_ = {};
        stale_ = false;
        l.unlock();
        Answer a = fetch(w);
        l.lock();
        if (want_.what != What::Nothing) continue;
        answer_ = std::move(a);
        version_++;
    }
}

} // namespace net
