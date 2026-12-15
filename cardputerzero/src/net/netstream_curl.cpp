/*
 * netstream_curl.cpp -- the Tab5's netstream.h, on libcurl: one station's
 * compressed bytes, in a ring, kept coming.
 *
 * netstream.c is bound to ESP-IDF's HTTP client, its sockets and its
 * memory. What it decides by is not, and is used here unchanged:
 * netplan.h (what an answer means, when to try again), icydemux.h (titles
 * out of the body), hlsplay.h, hlsseg.h and tsdemux.h (HLS).
 *
 * A station is a Session with a thread and a ring of its own. Stopping
 * one lets go of it and returns: a thread inside a DNS lookup cannot be
 * hurried, and the next station should not wait for it.
 *
 * Not here: netstream.c's splice, which finds where a reconnected
 * station's burst overlaps what was already played. A reconnect may repeat
 * a few seconds.
 *
 * SPDX-License-Identifier: MIT
 */
#include "netstream_curl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <strings.h>
#include <thread>
#include <vector>

#include "esp_log.h"
#include "esp_timer.h"
#include "http.h"

extern "C" {
#include "codecplan.h"
#include "hlsplay.h"
#include "hlsseg.h"
#include "icydemux.h"
#include "netstream.h"
#include "tsdemux.h"
}

namespace {

const char* TAG = "netstream";

/* src: netstream.c's. */
constexpr size_t kHlsText = 32 * 1024;
constexpr int kStaleTargets = 3;
/* src: netdec.c's REFILL_BYTES. It judges what a station is by its first
 * read, once; a short one, from a slow network, would be "unrecognised". */
constexpr size_t kFirstRead = 2048;

using Clock = std::chrono::steady_clock;

class Session {
public:
    Session(std::string url, std::string name) : url_(std::move(url)), name_(std::move(name)), ring_(NETSTREAM_RING_BYTES) {
        thread_ = std::thread([this] { run(); });
    }
    ~Session() {
        cancel();
        thread_.join();
    }
    void cancel() {
        {
            std::lock_guard<std::mutex> l(m_);
            cancel_ = true;
        }
        cv_.notify_all();
    }
    bool done() const { return done_; }
    bool wait_done(int ms) {
        std::unique_lock<std::mutex> l(m_);
        return cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return done_.load(); });
    }

    /* ms 0 is netdec.c topping up a window that holds whole frames: it is
     * left to use those. Filled to its 160 KB it would hold ten seconds,
     * and the titles below would be that early. */
    size_t read(uint8_t* out, size_t n, int ms) {
        if (!ms) return 0;
        std::unique_lock<std::mutex> l(m_);
        const auto limit = [this] { return cuts_.empty() ? w_ : cuts_.front(); };
        cv_.wait_for(l, std::chrono::milliseconds(ms), [&] { return cancel_ || done_ || (limit() != r_ && (r_ || w_ >= kFirstRead)) || !cuts_.empty(); });
        if (!r_ && w_ < kFirstRead && !done_ && cuts_.empty()) return 0;
        n = std::min<size_t>(n, limit() - r_);
        for (size_t i = 0; i < n;) {
            const size_t at = (r_ + i) % ring_.size(), run = std::min(n - i, ring_.size() - at);
            std::memcpy(out + i, &ring_[at], run);
            i += run;
        }
        r_ += n;
        while (!titles_.empty() && titles_.front().first <= r_) {
            title_ = titles_.front().second;
            titles_.pop_front();
            titled = true;
        }
        l.unlock();
        if (n) cv_.notify_all();
        return n;
    }
    bool next_body() {
        std::lock_guard<std::mutex> l(m_);
        if (cuts_.empty() || cuts_.front() != r_) return false;
        cuts_.pop_front();
        return true;
    }
    bool ended() {
        std::lock_guard<std::mutex> l(m_);
        return done_ && r_ == w_;
    }
    size_t buffered() {
        std::lock_guard<std::mutex> l(m_);
        return w_ - r_;
    }
    std::string name() { std::lock_guard<std::mutex> l(m_); return name_; }
    std::string title() { std::lock_guard<std::mutex> l(m_); return title_; }
    std::string why() { std::lock_guard<std::mutex> l(m_); return why_; }

    std::atomic<netstream_state_t> state{NETSTREAM_CONNECTING};
    std::atomic<int> failures{0}, status{0}, declared{0}, actual{0};
    std::atomic<bool> titled{false};

private:
    enum class End { Dropped, Over, Refused };

    /* All of it, waiting for room; false when the station is let go of. */
    bool put(const uint8_t* p, size_t n) {
        std::unique_lock<std::mutex> l(m_);
        if (n && cut_) {
            cuts_.push_back(w_);
            cut_ = false;
        }
        for (size_t i = 0; i < n;) {
            cv_.wait(l, [this] { return cancel_ || w_ - r_ < ring_.size(); });
            if (cancel_) return false;
            const size_t at = w_ % ring_.size();
            const size_t run = std::min({n - i, ring_.size() - at, static_cast<size_t>(ring_.size() - (w_ - r_))});
            std::memcpy(&ring_[at], p + i, run);
            i += run;
            w_ += run;
            cv_.notify_all();
        }
        if (n) state = NETSTREAM_PLAYING;
        got_ += n;
        return !cancel_;
    }
    bool sleep(int64_t ms) {
        std::unique_lock<std::mutex> l(m_);
        return !cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return cancel_.load(); });
    }
    void set_title(const std::string& t) {
        {
            std::lock_guard<std::mutex> l(m_);
            if (t == last_title_) return;
            last_title_ = t;
            titles_.emplace_back(w_, t);
        }
        ESP_LOGI(TAG, "title: \"%s\"", t.c_str());
    }
    void set_why(const std::string& w) {
        std::lock_guard<std::mutex> l(m_);
        why_ = w;
    }

    void run();
    End connect();
    End hls(std::string text, std::string base);
    End segment(const std::string& url, bool* gone);

    const std::string url_;
    std::mutex m_;
    std::condition_variable cv_;
    std::string name_, title_, why_;
    std::string last_title_;
    std::deque<std::pair<uint64_t, std::string>> titles_;   /* until the reader is there */
    std::vector<uint8_t> ring_;
    uint64_t r_ = 0, w_ = 0;
    std::deque<uint64_t> cuts_;     /* where a new connection's body starts */
    bool cut_ = false;              /* the next byte is one */
    uint64_t got_ = 0;              /* on this connection; the thread's */
    icydemux_t icy_{};
    hls_cursor_t cursor_{};         /* outlives a drop */
    std::atomic<bool> cancel_{false};
    std::atomic<bool> done_{false};
    std::thread thread_;
};

void Session::run() {
    int failed = 0;
    while (!cancel_) {
        ESP_LOGI(TAG, "%s", url_.c_str());
        got_ = 0;
        const End e = connect();
        if (cancel_) break;
        if (e == End::Over) {
            state = NETSTREAM_IDLE;
            break;
        }
        ESP_LOGW(TAG, "%s: %s", e == End::Refused ? "refused" : "dropped", why().c_str());
        if (netplan_made_progress(got_)) failed = 0;
        const int ms = e == End::Refused ? -1 : netplan_backoff_ms(failed++);
        failures = failed;
        if (ms < 0) {
            state = NETSTREAM_FAILED;
            break;
        }
        if (w_) cut_ = true;
        state = NETSTREAM_RETRYING;
        if (!sleep(ms)) break;
    }
    {
        std::lock_guard<std::mutex> l(m_);
        done_ = true;
    }
    cv_.notify_all();
}

/* One connection, to its end. */
Session::End Session::connect() {
    enum { Unknown, Audio, Text } kind = Unknown;
    std::string head;       /* the first bytes; a playlist, all of it */
    uint8_t audio[512];
    bool first = true, long_text = false;
    uint8_t tag[10];
    size_t tag_n = 0, tag_left = 0;

    const net::Reply r = net::get(url_, true, cancel_, [&](const net::Reply& r, const uint8_t* p, size_t n) {
        if (first) {
            first = false;
            state = NETSTREAM_BUFFERING;
            declared = r.kbps;
            if (netplan_name_usable(r.name.c_str())) {
                std::lock_guard<std::mutex> l(m_);
                name_ = r.name;
            }
            if (w_) icydemux_reconnect(&icy_, r.metaint);
            else icydemux_init(&icy_, r.metaint);
        }
        if (kind != Audio) {
            head.append(reinterpret_cast<const char*>(p), n);
            if (kind == Unknown) {
                if (head.size() < 7) return true;
                const size_t bom = head.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
                kind = codecplan_from_hls_type(r.type.c_str()) || head.compare(bom, 7, "#EXTM3U") == 0 ? Text : Audio;
            }
            if (kind == Text) {
                long_text = head.size() > kHlsText;
                return !long_text;
            }
            p = reinterpret_cast<const uint8_t*>(head.data());
            n = head.size();
        }
        /* In small pieces, so that a title is put where it was. */
        for (size_t at = 0; at < n; at += sizeof audio) {
            const uint32_t titles = icy_.titles;
            const size_t a = icydemux_feed(&icy_, p + at, std::min(n - at, sizeof audio), audio);
            /* An ID3 tag before the first frame, which netdec.c would wait
             * at for ever. */
            size_t from = 0;
            while (tag_n < 10 && from < a) {
                tag[tag_n++] = audio[from++];
                if (tag_n < 10) continue;
                tag_left = id3_skip_bytes(tag, 10);
                if (!tag_left && !put(tag, 10)) return false;
                if (tag_left) tag_left -= 10;
            }
            const size_t drop = std::min(tag_left, a - from);
            tag_left -= drop;
            from += drop;
            if (!put(audio + from, a - from)) return false;
            if (icy_.titles != titles) set_title(icy_.title);
        }
        return true;
    });
    status = r.status;
    if (cancel_) return End::Over;

    if (netplan_action(r.status) != NETPLAN_PLAY && r.status) {
        set_why("HTTP " + std::to_string(r.status));
        return netplan_action(r.status) == NETPLAN_FATAL ? End::Refused : End::Dropped;
    }
    if (kind == Text) {
        if (long_text || !hls_looks_like(head.data(), head.size())) {
            set_why("a playlist that is not HLS");
            return End::Refused;
        }
        return hls(head, r.url);
    }
    set_why(r.whole ? "the station closed the connection" : r.error);
    return r.bad_url ? End::Refused : End::Dropped;
}

/* netstream.c's hls_run(): the playlist again and again, and what is new
 * in it each time. */
Session::End Session::hls(std::string text, std::string base) {
    std::string error;
    const auto resolve = [](const std::string& from, const char* ref, size_t n, std::string& out) {
        char b[NETSTREAM_URL_MAX];
        if (!hls_resolve(from.c_str(), ref, n, b, sizeof b)) return false;
        out = b;
        return true;
    };
    if (hls_kind(text.data(), text.size()) == HLS_MASTER) {
        hls_choice_t c;
        const hls_err_t e = hls_pick_variant(text.data(), text.size(), &c);
        std::string at;
        if (e != HLS_OK || !resolve(base, text.data() + c.uri_off, c.uri_len, at)) {
            set_why(hls_err_name(e != HLS_OK ? e : HLS_ERR_URL));
            return End::Refused;
        }
        base = at;
        declared = static_cast<int>(c.bandwidth / 1000);
        if (!net::get_text(base, kHlsText, cancel_, text, error)) {
            set_why("HLS playlist: " + error);
            return End::Dropped;
        }
        if (hls_kind(text.data(), text.size()) == HLS_MASTER) {
            set_why(hls_err_name(HLS_ERR_EMPTY));
            return End::Refused;
        }
    }

    uint64_t last_end = 0;
    bool first = true;
    auto changed_at = Clock::now();
    while (!cancel_) {
        const auto fetched_at = Clock::now();
        hls_media_t m;
        const hls_err_t e = hls_parse_media(text.data(), text.size(), &m);
        if (e != HLS_OK) {
            set_why(hls_err_name(e));
            return e == HLS_ERR_KEY || e == HLS_ERR_FMP4 || e == HLS_ERR_NOT_HLS ? End::Refused : End::Dropped;
        }
        const uint64_t end = m.first_seq + static_cast<uint64_t>(m.n);
        const bool changed = first || end != last_end;
        if (changed) {
            last_end = end;
            changed_at = fetched_at;
        } else if (!m.endlist && fetched_at - changed_at > std::chrono::milliseconds(uint64_t{m.target_ms} * kStaleTargets)) {
            set_why("the HLS playlist stands still");
            return End::Dropped;
        }
        first = false;

        for (;;) {
            int i;
            uint64_t lost;
            const hls_next_t next = hls_next(&cursor_, &m, &i, &lost, nullptr);
            if (lost) ESP_LOGW(TAG, "HLS: %llu segments lost", static_cast<unsigned long long>(lost));
            if (next == HLS_NEXT_ENDED) return End::Over;
            if (next == HLS_NEXT_WAIT) break;
            const hls_seg_t& s = m.seg[i];
            std::string at;
            if (!resolve(base, text.data() + s.off, s.len, at)) {
                hls_advance(&cursor_);
                continue;
            }
            if (s.title_len) set_title(text.substr(s.title_off, s.title_len));
            const uint64_t before = got_;
            bool gone = false;
            const End r = segment(at, &gone);
            if (gone) break;            /* the playlist again, at the same place */
            if (r != End::Over) {
                /* Partly played already: its end lost rather than its
                 * start twice. */
                if (got_ > before) hls_advance(&cursor_);
                return r;
            }
            hls_advance(&cursor_);
        }

        const auto due = fetched_at + std::chrono::milliseconds(hls_reload_ms(&m, changed));
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(due - Clock::now()).count();
        if (left > 0 && !sleep(left)) break;
        if (!net::get_text(base, kHlsText, cancel_, text, error)) {
            set_why("HLS playlist: " + error);
            return End::Dropped;
        }
    }
    return End::Over;
}

/* One segment into the ring, out of whatever it is wrapped in. Over: all
 * of it. */
Session::End Session::segment(const std::string& url, bool* gone) {
    hlsseg_t s;
    hlsseg_begin(&s);
    auto ts = std::make_unique<tsdemux_t>();
    std::vector<uint8_t> out;
    const auto from_ts = [&](const uint8_t* p, size_t n) {
        out.resize(n + TSDEMUX_OUT_SLACK);
        return put(out.data(), tsdemux_feed(ts.get(), p, n, out.data())) && !ts->err;
    };
    const net::Reply r = net::get(url, false, cancel_, [&](const net::Reply&, const uint8_t* p, size_t n) {
        if (s.kind == HLSSEG_TS) return from_ts(p, n);
        const uint8_t* part[2];
        size_t len[2];
        hlsseg_feed(&s, p, n, part, len);
        if (s.kind == HLSSEG_FMP4) return false;
        if (s.kind == HLSSEG_TS) {      /* just now: what it held back, and the rest */
            tsdemux_init(ts.get());
            return from_ts(s.look, s.ln) && from_ts(p + s.used, n - s.used);
        }
        return put(part[0], len[0]) && put(part[1], len[1]);
    });
    status = r.status;
    if (cancel_) return End::Over;
    if (r.status == 404 || r.status == 410) {
        *gone = true;
        /* Not at once again, if the playlist is already due. */
        sleep(500);
        return End::Over;
    }
    if (s.kind == HLSSEG_UNKNOWN && r.whole) {
        const uint8_t* tail = nullptr;
        const size_t n = hlsseg_end(&s, &tail);
        if (n && !put(tail, n)) return End::Over;
    }
    if (s.kind == HLSSEG_FMP4) {
        set_why(hls_err_name(HLS_ERR_FMP4));
        return End::Refused;
    }
    if (s.kind == HLSSEG_TS && (ts->err || (r.whole && ts->audio_pid < 0))) {
        set_why(tsdemux_err_name(ts->err ? ts->err : TSDEMUX_ERR_NO_AUDIO));
        return End::Refused;
    }
    if (!r.whole || netplan_action(r.status) != NETPLAN_PLAY) {
        set_why("HLS segment: " + (r.status && r.status != 200 ? "HTTP " + std::to_string(r.status) : r.error));
        return End::Dropped;
    }
    return End::Over;
}

/* The one that plays, and those still letting go. */
std::mutex s_mutex;
std::shared_ptr<Session> s_now;
std::list<std::shared_ptr<Session>> s_old;

std::shared_ptr<Session> now() {
    std::lock_guard<std::mutex> l(s_mutex);
    return s_now;
}

void copy_out(const std::string& s, char* out, size_t size) {
    if (!out || !size) return;
    const size_t n = std::min(s.size(), size - 1);
    std::memcpy(out, s.data(), n);
    out[n] = 0;
}

} // namespace

extern "C" {

bool netstream_init(void) { return true; }

bool netstream_play(const char* url, const char* name) {
    if (!url || !*url || std::strlen(url) >= NETSTREAM_URL_MAX) return false;
    netstream_stop();
    auto s = std::make_shared<Session>(url, name ? name : "");
    std::lock_guard<std::mutex> l(s_mutex);
    s_now = std::move(s);
    return true;
}

void netstream_stop(void) {
    std::list<std::shared_ptr<Session>> gone;       /* joined outside the lock */
    std::lock_guard<std::mutex> l(s_mutex);
    if (s_now) {
        s_now->cancel();
        s_old.push_back(std::move(s_now));
        s_now.reset();
    }
    for (auto i = s_old.begin(); i != s_old.end();) {
        auto next = std::next(i);
        if ((*i)->done()) gone.splice(gone.end(), s_old, i);
        i = next;
    }
}

bool netstream_stop_wait(int timeout_ms) {
    const auto s = now();
    netstream_stop();
    return !s || s->wait_done(timeout_ms);
}

size_t netstream_read(void* buf, size_t n, int timeout_ms) {
    const auto s = now();
    return s ? s->read(static_cast<uint8_t*>(buf), n, timeout_ms) : 0;
}

netstream_state_t netstream_state(void) {
    const auto s = now();
    return s ? s->state.load() : NETSTREAM_IDLE;
}
size_t netstream_buffered(void) {
    const auto s = now();
    return s ? s->buffered() : 0;
}
int netstream_declared_kbps(void) {
    const auto s = now();
    return s ? s->declared.load() : 0;
}
void netstream_set_actual_kbps(int kbps) {
    if (const auto s = now()) s->actual = kbps;
}
int netstream_actual_kbps(void) {
    const auto s = now();
    return s ? s->actual.load() : 0;
}
int netstream_failures(void) {
    const auto s = now();
    return s ? s->failures.load() : 0;
}
int netstream_last_status(void) {
    const auto s = now();
    return s ? s->status.load() : 0;
}
void netstream_name(char* out, size_t size) {
    const auto s = now();
    copy_out(s ? s->name() : "", out, size);
}
void netstream_title(char* out, size_t size) {
    const auto s = now();
    copy_out(s ? s->title() : "", out, size);
}
bool netstream_has_title(void) {
    const auto s = now();
    return s && s->titled;
}

} // extern "C"

namespace net {

bool next_body() {
    const auto s = now();
    return s && s->next_body();
}
bool ended() {
    const auto s = now();
    return !s || s->ended();
}
std::string failure() {
    const auto s = now();
    return s ? s->why() : "";
}
void shutdown() {
    netstream_stop();
    std::list<std::shared_ptr<Session>> old;
    {
        std::lock_guard<std::mutex> l(s_mutex);
        old.swap(s_old);
    }
}

} // namespace net
