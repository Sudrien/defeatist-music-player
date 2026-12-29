/* SPDX-License-Identifier: MIT */
#include "downloads.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <strings.h>
#include <unistd.h>

#include "esp_log.h"
#include "http.h"
#include "podparse.h"

extern "C" {
#include "netplan.h"
}

namespace net {
namespace {

namespace fs = std::filesystem;
const char* TAG = "download";

/* A page, or a server saying in 200's words what went wrong (Subsonic's
 * does): no recording is any of these. */
bool is_words(const std::string& type) {
    for (const char* t : {"text/", "application/json", "application/xml"}) if (!strncasecmp(type.c_str(), t, strlen(t))) return true;
    return false;
}

} // namespace

Downloads::Downloads() : thread_([this] { run(); }) {}

Downloads::~Downloads() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void Downloads::add(const std::string& url, const std::string& folder, const std::string& file, const std::string& ext) {
    std::lock_guard<std::mutex> l(m_);
    const auto i = std::find_if(items_.begin(), items_.end(), [&](const Item& x) { return x.url == url; });
    if (i != items_.end()) {
        if (i->state == State::Waiting || i->state == State::Running) return;
        items_.erase(i);
    }
    items_.push_back({url, folder, file, State::Waiting, -1, "", 0, -1, ext});
    cv_.notify_all();
}

void Downloads::cancel(const std::string& url) {
    std::lock_guard<std::mutex> l(m_);
    items_.erase(std::remove_if(items_.begin(), items_.end(), [&](const Item& x) { return x.url == url; }), items_.end());
    if (now_ == url) stop_ = true;
    cv_.notify_all();
}

Downloads::Item Downloads::look(const std::string& url) {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& i : items_) if (i.url == url) return i;
    Item none;
    none.state = State::None;
    return none;
}

bool Downloads::busy() {
    std::lock_guard<std::mutex> l(m_);
    return std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.state == State::Waiting || i.state == State::Running; });
}

bool Downloads::take_ended(Item& out) {
    std::lock_guard<std::mutex> l(m_);
    if (ended_.empty()) return false;
    out = std::move(ended_.front());
    ended_.pop_front();
    return true;
}

Downloads::Item Downloads::current() {
    std::lock_guard<std::mutex> l(m_);
    for (const State s : {State::Running, State::Waiting}) for (const auto& i : items_) if (i.state == s) return i;
    Item none;
    none.state = State::None;
    return none;
}

void Downloads::set_progress(const std::string& url, int64_t got, int64_t whole) {
    std::lock_guard<std::mutex> l(m_);
    for (auto& i : items_) {
        if (i.url != url) continue;
        i.percent = whole > 0 ? static_cast<int>(got * 100 / whole) : -1;
        i.got = got;
        i.whole = whole;
    }
}

void Downloads::run() {
    std::unique_lock<std::mutex> l(m_);
    for (;;) {
        const auto next = [this] { return std::find_if(items_.begin(), items_.end(), [](const Item& i) { return i.state == State::Waiting; }); };
        cv_.wait(l, [&] { return quit_ || next() != items_.end(); });
        if (quit_) return;
        next()->state = State::Running;
        const Item item = *std::find_if(items_.begin(), items_.end(), [](const Item& i) { return i.state == State::Running; });
        now_ = item.url;
        stop_ = false;
        l.unlock();
        std::string path;
        const State s = fetch(item, path);
        l.lock();
        now_.clear();
        const auto i = std::find_if(items_.begin(), items_.end(), [&](const Item& x) { return x.url == item.url && x.state == State::Running; });
        if (i == items_.end()) continue;        /* cancelled */
        i->state = s;
        i->path = path;
        ended_.push_back(*i);
        if (s == State::Done) items_.erase(i);
    }
}

Downloads::State Downloads::fetch(const Item& item, std::string& path) {
    const fs::path folder = item.folder;
    const fs::path partial = folder.parent_path() / ".partial" / folder.filename();
    const std::string part = (partial / (item.file + ".part")).string();
    std::error_code ec;
    fs::create_directories(partial, ec);
    fs::create_directories(folder, ec);
    const int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        ESP_LOGW(TAG, "%s: %s", part.c_str(), std::strerror(errno));
        return State::Failed;
    }

    int64_t have = 0, whole = -1;
    std::string same, ext;          /* the server's word for which file it is */
    State result = State::Failed;
    for (int failed = 0; !stop_;) {
        int write_error = 0;
        bool first = true, page = false;
        const int64_t before = have;
        Ask ask{item.url};
        if (have) ask.headers = {"Range: bytes=" + std::to_string(have) + "-", "If-Range: " + same};
        const Reply r = get(ask, stop_, [&](const Reply& r, const uint8_t* p, size_t n) {
            if (first) {
                first = false;
                if (is_words(r.type)) {
                    page = true;
                    return false;
                }
                if (r.status != 206) {          /* from the start, asked or not */
                    have = 0;
                    if (ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) != 0) write_error = errno;
                }
                whole = r.length < 0 ? -1 : have + r.length;
                /* A weak ETag does not promise the same bytes. */
                same = !r.etag.empty() && r.etag[0] == '"' ? r.etag : r.modified;
                char e[8];
                ext = !item.ext.empty() ? item.ext : podparse_ext(item.url.c_str(), r.type.c_str(), e);
            }
            for (size_t i = 0; i < n && !write_error;) {
                const ssize_t w = ::write(fd, p + i, n - i);
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) write_error = w ? errno : ENOSPC;
                else i += static_cast<size_t>(w);
            }
            if (write_error) return false;
            have += static_cast<int64_t>(n);
            set_progress(item.url, have, whole);
            return true;
        });
        if (stop_) break;
        if (write_error) {
            ESP_LOGW(TAG, "%s: %s", part.c_str(), std::strerror(write_error));
            if (write_error == ENOSPC || write_error == EDQUOT) result = State::Full;
            break;
        }
        if (r.whole && have && netplan_action(r.status) == NETPLAN_PLAY) {
            if (fsync(fd) != 0) break;
            path = (folder / (item.file + "." + ext)).string();
            if (std::rename(part.c_str(), path.c_str()) == 0) result = State::Done;
            else ESP_LOGW(TAG, "%s: %s", path.c_str(), std::strerror(errno));
            break;
        }
        ESP_LOGW(TAG, "%s: %s", shown(item.url).c_str(), page ? "a page, not a recording" : r.error.empty() ? ("HTTP " + std::to_string(r.status)).c_str() : r.error.c_str());
        if (page || r.bad_url || (r.status && netplan_action(r.status) == NETPLAN_FATAL)) break;
        if (have > before) failed = 0;
        if (same.empty()) have = 0;             /* then there is no going on */
        const int ms = netplan_backoff_ms(failed++);
        if (ms < 0) break;
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return stop_.load(); });
    }
    close(fd);
    if (result != State::Done) std::remove(part.c_str());
    /* Each goes if it is empty. */
    rmdir(partial.c_str());
    rmdir(partial.parent_path().c_str());
    rmdir(folder.c_str());
    return result;
}

} // namespace net
