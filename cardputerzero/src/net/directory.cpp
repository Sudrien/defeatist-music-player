/* SPDX-License-Identifier: MIT */
#include "directory.h"

#include <chrono>
#include <cstdlib>

#include "esp_log.h"
#include "esp_timer.h"
#include "http.h"

namespace net {
namespace {

const char* TAG = "directory";
constexpr size_t kMaxBody = 256 * 1024;     /* 50 stations are some 10 KB */

/* radiobrowser.h makes whole URLs; which server is fetch()'s affair. */
std::string path_of(const char* url) {
    const std::string u = url;
    const size_t at = u.find('/', u.find("://") + 3);
    return at == std::string::npos ? "" : u.substr(at);
}

} // namespace

Directory::Directory() : thread_([this] { run(); }) {}

Directory::~Directory() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void Directory::ask(radiobrowser_kind_t kind, const std::string& value) {
    char url[RADIOBROWSER_URL_MAX];
    const bool ok = radiobrowser_list_url(url, sizeof url, "-", kind, value.c_str());
    std::lock_guard<std::mutex> l(m_);
    list_.clear();
    version_++;
    state_ = ok ? State::Asking : State::Here;      /* nothing is called that */
    wanted_ = ok ? path_of(url) : "";
    cv_.notify_all();
}

Directory::State Directory::answer(std::vector<station_t>& out, uint32_t& version) {
    std::lock_guard<std::mutex> l(m_);
    if (version != version_) out = list_;
    version = version_;
    return state_;
}

void Directory::count_play(const std::string& uuid) {
    char url[RADIOBROWSER_URL_MAX];
    if (!radiobrowser_uuid_ok(uuid.c_str()) || !radiobrowser_click_url(url, sizeof url, "-", uuid.c_str())) return;
    std::lock_guard<std::mutex> l(m_);
    played_ = path_of(url);
    cv_.notify_all();
}

bool Directory::fetch(const std::string& path, std::string& body) {
    static const char* const hosts[RADIOBROWSER_HOST_COUNT] = RADIOBROWSER_HOSTS;
    std::vector<std::string> servers;
    if (const char* d = std::getenv("DEFEATIST_DIRECTORY")) servers.push_back(d);
    else for (const char* h : hosts) servers.push_back(std::string("https://") + h);
    std::string error;
    for (const auto& s : servers) {
        const int64_t wait = last_us_ ? last_us_ + RADIOBROWSER_MIN_GAP_MS * 1000 - esp_timer_get_time() : 0;
        if (wait > 0) std::this_thread::sleep_for(std::chrono::microseconds(wait));
        const bool ok = get_text(s + path, kMaxBody, quit_, body, error);
        last_us_ = esp_timer_get_time();
        if (ok) return true;
        if (quit_) return false;
        ESP_LOGW(TAG, "%s%s: %s", s.c_str(), path.c_str(), error.c_str());
    }
    return false;
}

void Directory::run() {
    std::unique_lock<std::mutex> l(m_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || !wanted_.empty() || !played_.empty(); });
        if (quit_) return;
        std::string body;
        if (wanted_.empty()) {
            const std::string path = std::move(played_);
            played_.clear();
            l.unlock();
            fetch(path, body);      /* its answer is of no use here */
            l.lock();
            continue;
        }
        const std::string path = std::move(wanted_);
        wanted_.clear();
        const uint32_t version = version_;
        l.unlock();
        const auto kept = cache_.find(path);
        bool ok = kept != cache_.end() && esp_timer_get_time() - kept->second.at_us < int64_t{RADIOBROWSER_CACHE_MS} * 1000;
        std::vector<station_t> list;
        if (ok) {
            list = kept->second.list;
        } else if ((ok = fetch(path, body))) {
            list.resize(STATIONLIST_MAX);
            list.resize(static_cast<size_t>(stationlist_parse(body.data(), body.size(), list.data(), STATIONLIST_MAX, nullptr)));
            if (cache_.size() > 20) cache_.clear();
            cache_[path] = {esp_timer_get_time(), list};
        }
        l.lock();
        if (version != version_) continue;      /* something else was asked since */
        list_ = std::move(list);
        state_ = ok ? State::Here : State::NoAnswer;
        version_++;
    }
}

} // namespace net
