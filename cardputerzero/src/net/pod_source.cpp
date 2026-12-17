/* SPDX-License-Identifier: MIT */
#include "pod_source.h"

#include <cstdlib>
#include <ctime>

#include "esp_log.h"
#include "http.h"
#include "podparse.h"

namespace net {
namespace {

const char* TAG = "podcasts";
/* src: podindex.c's 4 MB for a feed, with room: some carry every episode
 * since 2005. */
constexpr size_t kMaxBody = 16 * 1024 * 1024;
constexpr const char* kApi = "/api/1.0/";

} // namespace

PodSource::PodSource() : thread_([this] { run(); }) {}

PodSource::~PodSource() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = stale_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void PodSource::want(Want w) {
    std::lock_guard<std::mutex> l(m_);
    answer_ = {};
    answer_.state = State::Asking;
    answer_.show = w.show;
    version_++;
    want_ = std::move(w);
    stale_ = true;
    cv_.notify_all();
}

void PodSource::ask_popular(const app::IndexKey& k) { want({What::Popular, "", {}, k}); }
void PodSource::ask_search(const std::string& term, const app::IndexKey& k) { want({What::Search, term, {}, k}); }
void PodSource::ask_episodes(const app::Show& s, const app::IndexKey& k) { want({What::Episodes, "", s, k}); }

void PodSource::answer(Answer& out, uint32_t& version) {
    std::lock_guard<std::mutex> l(m_);
    if (version == version_) return;
    out = answer_;
    version = version_;
}

PodSource::Answer PodSource::fetch(const Want& w) {
    Answer a;
    a.show = w.show;
    const bool index = w.what != What::Episodes || w.show.id;
    std::string url = w.show.url;
    std::vector<std::string> headers;
    if (index) {
        const char* base = std::getenv("DEFEATIST_PODCASTINDEX");
        url = std::string(base ? base : "https://api.podcastindex.org") + kApi;
        if (w.what == What::Popular) {
            url += "podcasts/trending?max=40";
        } else if (w.what == What::Search) {
            char term[512];
            if (!podparse_term(w.term.c_str(), term, sizeof term)) return a;       /* nothing is called that */
            url += std::string("search/byterm?max=40&q=") + term;
        } else {
            url += "episodes/byfeedid?max=200&id=" + std::to_string(w.show.id);
        }
        char h[3][PODPARSE_HEADER];
        if (!podparse_sign(w.key.key.c_str(), w.key.secret.c_str(), std::time(nullptr), h)) {
            a.state = State::Refused;
            return a;
        }
        headers.assign(h, h + 3);
    }

    std::string body, error;
    int status = 0;
    if (!get_text(url, kMaxBody, stale_, body, error, headers, &status)) {
        ESP_LOGW(TAG, "%s: %s", url.c_str(), error.c_str());
        a.state = index && (status == 401 || status == 403) ? State::Refused : State::NoAnswer;
        return a;
    }

    const auto episode = [](const podparse_ep_t* e, void* to) {
        char file[PODPARSE_NAME];
        podparse_file(e->published, e->title, file);
        static_cast<Answer*>(to)->episodes.push_back({e->title, e->url, file, e->duration, e->published, e->size});
    };
    int n;
    if (w.what != What::Episodes) {
        n = podparse_index_shows(body.data(), body.size(), [](int64_t id, const char* title, void* to) {
            static_cast<Answer*>(to)->shows.push_back({id, "", title});
        }, &a);
    } else if (index) {
        n = podparse_index_episodes(body.data(), body.size(), episode, &a);
    } else {
        char title[256];
        n = podparse_feed(body.data(), body.size(), title, sizeof title, episode, &a);
        if (a.show.title.empty()) a.show.title = title[0] ? title : w.show.url;
    }
    ESP_LOGI(TAG, "%s: %d", url.c_str(), n);
    if (n < 0) a.state = index ? State::NoAnswer : State::NotAFeed;
    return a;
}

void PodSource::run() {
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
