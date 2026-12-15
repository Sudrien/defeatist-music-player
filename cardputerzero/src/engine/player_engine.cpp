/*
 * player_engine.cpp -- see player_engine.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "player_engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_timer.h"

namespace engine {
namespace {

const char* TAG = "engine";

/* src: chosen. 2^20 frames: 24 s at 44.1 kHz, which is what the Tab5's
 * ring holds, and 5 s at 192. 4 MB. */
constexpr size_t kRing = size_t{1} << 20;

/* src: chosen. Pause, resume and a jump ramp over this rather than click. */
constexpr double kRampSec = 0.005;

/* player.c PREV_RUN_MS: a second Previous within this steps back. */
constexpr int64_t kPrevRunUs = 2500 * 1000;

double volume_gain(int percent) {
    if (percent <= 0) return 0;
    if (percent >= 100) return 1;
    return std::pow(10.0, (percent - 100) * 0.5 / 20);
}

/* One frame of `ch` channels as two. 5.1 in the order libavcodec gives it
 * (L R C LFE Ls Rs) is mixed, scaled so that it cannot clip; for any
 * other count the first two are the front pair. */
void to_stereo(const int16_t* in, int ch, int16_t* out) {
    if (ch == 6) {
        constexpr double k = 0.7071, n = 1 / (1 + 2 * k);
        out[0] = static_cast<int16_t>(std::lrint(n * (in[0] + k * in[2] + k * in[4])));
        out[1] = static_cast<int16_t>(std::lrint(n * (in[1] + k * in[2] + k * in[5])));
        return;
    }
    out[0] = in[0];
    out[1] = in[ch > 1 ? 1 : 0];
}

} // namespace

PlayerEngine::PlayerEngine() : block_(DECODER_MAX_INT16), ring_(kRing * 2) {
    decoder_register_codecs();
    playlist_init();
    thread_ = std::thread([this] { run(); });
}

PlayerEngine::~PlayerEngine() {
    {
        std::lock_guard<std::mutex> l(cmd_mutex_);
        quit_ = true;
    }
    cmd_cv_.notify_all();
    thread_.join();
    close_decoder();
    playlist_clear();
}

/* ------------------------------------------------------------------ */
/* Controls                                                            */
/* ------------------------------------------------------------------ */

void PlayerEngine::send(Command c) {
    {
        std::lock_guard<std::mutex> l(cmd_mutex_);
        cmds_.push_back(std::move(c));
    }
    cmd_cv_.notify_all();
}

/* Choosing something is asking to hear it, paused before or not
 * (player.c, choose_to_hear()); next, previous and seek stay paused. */
void PlayerEngine::open(const std::string& path) {
    playing_ = true;
    send({Command::Open, path, 0});
}
void PlayerEngine::play_index(int index) {
    playing_ = true;
    send({Command::Index, {}, index});
}
void PlayerEngine::next() { send({Command::Next, {}, 0}); }
void PlayerEngine::prev() { send({Command::Prev, {}, 0}); }
void PlayerEngine::seek(uint32_t sec) { send({Command::Seek, {}, static_cast<int>(std::min<uint32_t>(sec, INT32_MAX))}); }
void PlayerEngine::stop() { send({Command::Stop, {}, 0}); }

void PlayerEngine::set_paused(bool paused) {
    playing_ = !paused;
    wake();
}

void PlayerEngine::set_order(play_order_t order) { order_ = order; }
void PlayerEngine::set_volume(int percent) { volume_ = std::clamp(percent, 0, 100); }

void PlayerEngine::on_wake(std::function<void()> f) {
    std::lock_guard<std::mutex> l(wake_mutex_);
    wake_ = std::move(f);
}

void PlayerEngine::wake() {
    std::lock_guard<std::mutex> l(wake_mutex_);
    if (wake_) wake_();
}

PlayerStatus PlayerEngine::status() const {
    PlayerStatus s;
    s.count = playlist_count();
    std::lock_guard<std::mutex> l(ring_mutex_);
    s.state = !active_ ? PlayState::Stopped : playing_ ? PlayState::Playing : PlayState::Paused;
    s.tracks = tracks_;
    s.underruns = underruns_;
    s.error = error_;
    if (!segs_.empty()) {
        const Segment& g = segs_.front();
        s.path = g.path;
        s.index = g.index;
        s.len_sec = g.len_sec;
        s.rate = g.rate;
        s.pos_ms = g.base_ms + (rpos_ - g.start) * 1000 / g.rate;
    } else if (active_) {       /* opened, and nothing decoded yet */
        s.path = opening_;
        s.index = opening_index_;
    }
    return s;
}

/* ------------------------------------------------------------------ */
/* The output's side                                                   */
/* ------------------------------------------------------------------ */

uint32_t PlayerEngine::wanted_rate() const {
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (wpos_ == rpos_) return 0;
    /* render() moves past a segment when it gives its last frame, so the
     * front one is what is next. */
    return segs_.front().rate;
}

bool PlayerEngine::wants_output() const {
    std::lock_guard<std::mutex> l(ring_mutex_);
    return playing_ && wpos_ != rpos_;
}

size_t PlayerEngine::render(int32_t* out, size_t frames, uint32_t rate) {
    const bool playing = playing_;
    const double target = volume_gain(volume_);
    const double step = 1 / (kRampSec * rate);
    size_t n = 0;

    std::lock_guard<std::mutex> l(ring_mutex_);
    if (tail_rate_ == rate) {
        while (n < frames && tail_pos_ < tail_.size()) {
            out[n * 2] = tail_[tail_pos_];
            out[n * 2 + 1] = tail_[tail_pos_ + 1];
            tail_pos_ += 2;
            n++;
        }
    }
    if (!playing && rpos_ == wpos_) fade_ = 0;      /* whatever comes waits */

    while (n < frames && rpos_ < wpos_ && segs_.front().rate == rate) {
        if (!playing && fade_ <= 0) break;
        uint64_t end = wpos_;
        if (segs_.size() > 1) end = std::min(end, segs_[1].start);
        while (n < frames && rpos_ < end) {
            if (playing) {
                fade_ = std::min(1.0, fade_ + step);
            } else if ((fade_ = std::max(0.0, fade_ - step)) <= 0) {
                break;
            }
            /* Not while going down to a pause: the sleep timer pauses at 0 and
             * then puts the volume back. */
            if (playing) gain_ = gain_ < target ? std::min(target, gain_ + step) : std::max(target, gain_ - step);
            const double g = gain_ * fade_;
            const int16_t* s = &ring_[(rpos_ & (kRing - 1)) * 2];
            for (int c = 0; c < 2; c++) {
                out[n * 2 + c] = g >= 1 ? static_cast<int32_t>(s[c]) * 65536
                                        : static_cast<int32_t>(std::lrint(s[c] * 65536.0 * g));
            }
            rpos_++;
            n++;
        }
        while (segs_.size() > 1 && segs_[1].start <= rpos_) {
            segs_.pop_front();
            if (segs_.front().begins) tracks_++;
        }
    }
    if (n) dry_ = false;

    if (rpos_ == wpos_ && active_) {
        if (ended_) {
            active_ = false;
        } else if (playing && n < frames && !dry_ && !segs_.empty() && rpos_ > segs_.front().start) {
            dry_ = true;
            underruns_++;
        }
    }
    std::memset(out + n * 2, 0, (frames - n) * 2 * sizeof *out);
    return n;
}

/* ------------------------------------------------------------------ */
/* The decode thread                                                   */
/* ------------------------------------------------------------------ */

void PlayerEngine::run() {
    std::unique_lock<std::mutex> l(cmd_mutex_);
    while (!quit_) {
        if (!cmds_.empty()) {
            const Command c = std::move(cmds_.front());
            cmds_.pop_front();
            l.unlock();
            handle(c);
            l.lock();
            continue;
        }
        const bool waiting = pend_pos_ < pend_.size();
        if (!waiting && (!dec_ || ended_)) {
            cmd_cv_.wait(l, [this] { return quit_ || !cmds_.empty(); });
            continue;
        }
        l.unlock();
        bool moved = true;
        if (waiting) moved = push();
        else decode_block();
        l.lock();
        /* The ring is full, seconds of it: looked at again shortly rather
         * than making the sound's thread signal. */
        if (!moved) {
            cmd_cv_.wait_for(l, std::chrono::milliseconds(20), [this] { return quit_ || !cmds_.empty(); });
        }
    }
}

void PlayerEngine::close_decoder() {
    if (dec_) decoder_close(dec_);
    dec_ = nullptr;
}

/* Open a track to be decoded next, after what is queued. */
bool PlayerEngine::start(const std::string& path, int index) {
    close_decoder();
    dec_ = decoder_open(path.c_str());
    if (!dec_) {
        ESP_LOGW(TAG, "%s will not open", path.c_str());
        std::lock_guard<std::mutex> l(ring_mutex_);
        error_ = path;
        return false;
    }
    dec_path_ = path;
    dec_index_ = index;
    dec_base_ms_ = 0;
    dec_begins_ = dec_new_ = true;
    dec_len_ = decoder_duration_sec(dec_);
    std::lock_guard<std::mutex> l(ring_mutex_);
    active_ = true;
    ended_ = false;
    opening_ = path;
    opening_index_ = index;
    return true;
}

/* `path`, or the first after it that opens. */
void PlayerEngine::start_from(const std::string& path, int index) {
    if (index >= 0) playlist_set_current(index);
    if (!start(path, index)) {
        fruitless_++;
        advance();
    }
}

/* The decoded track is over: the next by the play order, or the end. */
void PlayerEngine::advance() {
    char path[1024];
    while (fruitless_ <= playlist_count() && playlist_next_copy(order_, path, sizeof path)) {
        if (start(path, playlist_current())) return;
        fruitless_++;
    }
    std::lock_guard<std::mutex> l(ring_mutex_);
    ended_ = true;
    if (rpos_ == wpos_) active_ = false;
}

/* Away from what is heard, to another track, at once. */
void PlayerEngine::jump(const std::string& path, int index) {
    drop_queued();
    fruitless_ = 0;
    start_from(path, index);
}

void PlayerEngine::drop_queued() {
    pend_.clear();
    pend_pos_ = 0;
    std::lock_guard<std::mutex> l(ring_mutex_);
    tail_.clear();
    tail_pos_ = 0;
    if (rpos_ < wpos_ && fade_ > 0) {
        tail_rate_ = segs_.front().rate;
        uint64_t n = static_cast<uint64_t>(kRampSec * tail_rate_);
        n = std::min(n, (segs_.size() > 1 ? segs_[1].start : wpos_) - rpos_);
        for (uint64_t i = 0; i < n; i++) {
            const double g = gain_ * fade_ * static_cast<double>(n - i) / static_cast<double>(n + 1);
            const int16_t* s = &ring_[((rpos_ + i) & (kRing - 1)) * 2];
            for (int c = 0; c < 2; c++) tail_.push_back(static_cast<int32_t>(std::lrint(s[c] * 65536.0 * g)));
        }
        fade_ = 0;
    } else {
        gain_ = volume_gain(volume_);       /* from silence: no ramp to hear */
    }
    rpos_ = wpos_;
    segs_.clear();
    ended_ = false;
}

/* What is heard, and whether another track is already queued behind it. */
bool PlayerEngine::heard(Segment* out, bool* more) const {
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (segs_.empty()) return false;
    *out = segs_.front();
    *more = segs_.size() > 1;
    return true;
}

/* Put the list's cursor on what is heard: the decoder, being ahead, has
 * moved it. The place is tried before the path, for a list that has the
 * same file twice. */
bool PlayerEngine::locate(const Segment& s) {
    char path[1024];
    int at = s.index;
    if (!playlist_path_copy(at, path, sizeof path) || s.path != path) at = playlist_index_of(s.path.c_str());
    if (at < 0) return false;
    playlist_set_current(at);
    return true;
}

void PlayerEngine::seek_heard(uint32_t sec) {
    Segment h;
    bool more = false;
    if (!heard(&h, &more)) return;

    /* The decoder may be a track further on; then the one heard is opened
     * again, and what it was doing is given up only if the seek works. */
    const bool ours = dec_ && !more && dec_path_ == h.path;
    decoder_t* d = ours ? dec_ : decoder_open(h.path.c_str());
    if (!d) return;
    if (h.len_sec && sec >= h.len_sec) sec = h.len_sec - 1;
    uint32_t cs = 0;
    const esp_err_t e = decoder_seek_sec_at_cs(d, sec, &cs);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "no seek to %u s: %s", static_cast<unsigned>(sec), esp_err_to_name(e));
        if (!ours) decoder_close(d);
        return;
    }
    if (!ours) {
        close_decoder();
        dec_ = d;
        dec_path_ = h.path;
        dec_index_ = h.index;
        dec_len_ = h.len_sec;
        locate(h);
    }
    drop_queued();
    dec_base_ms_ = uint64_t{cs} * 10;
    dec_begins_ = false;
    dec_new_ = true;
    std::lock_guard<std::mutex> l(ring_mutex_);
    active_ = true;
    /* Known at once, not when the first block has been decoded. */
    segs_.push_back({wpos_, h.rate, dec_base_ms_, h.path, h.index, h.len_sec, false});
}

void PlayerEngine::handle(const Command& c) {
    char path[1024];
    Segment h;
    bool more = false;
    const bool run_on = c.kind == Command::Prev && prev_at_us_ && esp_timer_get_time() - prev_at_us_ < kPrevRunUs;
    prev_at_us_ = 0;

    switch (c.kind) {
    case Command::Open: {
        struct stat st {};
        std::string dir = c.path, file;
        while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
        if (stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
            file = dir;
            const size_t slash = dir.rfind('/');
            dir = slash == std::string::npos ? "." : slash ? dir.substr(0, slash) : "/";
            if (slash == std::string::npos) file = "./" + file;
        }
        const esp_err_t e = playlist_load_dir(dir.c_str());
        if (e != ESP_OK) ESP_LOGW(TAG, "%s: %s", dir.c_str(), esp_err_to_name(e));
        const int at = file.empty() ? 0 : playlist_index_of(file.c_str());
        if (at >= 0 && playlist_path_copy(at, path, sizeof path)) {
            jump(path, at);
        } else if (!file.empty()) {
            jump(file, -1);
        } else {
            drop_queued();
            close_decoder();
            std::lock_guard<std::mutex> l(ring_mutex_);
            active_ = false;
            error_ = c.path;
        }
        break;
    }
    case Command::Index:
        if (playlist_path_copy(c.value, path, sizeof path)) jump(path, c.value);
        break;
    case Command::Next: {
        if (!heard(&h, &more)) break;
        {
            /* Already decoded: drop this track's samples and no more. */
            std::lock_guard<std::mutex> l(ring_mutex_);
            size_t k = 1;
            while (k < segs_.size() && segs_[k].index == h.index && segs_[k].path == h.path) k++;
            if (k < segs_.size() && segs_[k].begins) {
                rpos_ = segs_[k].start;
                segs_.erase(segs_.begin(), segs_.begin() + static_cast<long>(k));
                tracks_++;
                fade_ = 0;
                break;
            }
        }
        if (!locate(h)) break;
        const play_order_t o = order_;
        const bool one = o == PLAY_ORDER_ONE || o == PLAY_ORDER_REPEAT_ONE;
        if (playlist_next_copy(one ? PLAY_ORDER_ALL : o, path, sizeof path)) {
            jump(path, playlist_current());
        } else {
            playlist_set_current(dec_index_);
        }
        break;
    }
    case Command::Prev:
        if (!heard(&h, &more)) break;
        if (run_on && locate(h) && playlist_current() > 0) {
            const int at = playlist_current() - 1;
            if (playlist_path_copy(at, path, sizeof path)) jump(path, at);
        } else {
            seek_heard(0);
        }
        prev_at_us_ = esp_timer_get_time();
        break;
    case Command::Seek:
        seek_heard(static_cast<uint32_t>(c.value));
        break;
    case Command::Stop:
        drop_queued();
        close_decoder();
        std::lock_guard<std::mutex> l(ring_mutex_);
        active_ = false;
        break;
    }
    wake();
}

void PlayerEngine::decode_block() {
    decoder_info_t info{};
    const int n = decoder_read(dec_, block_.data(), static_cast<int>(block_.size()), &info);
    if (n <= 0 || info.channels <= 0 || info.sample_rate <= 0) {
        if (n < 0) {
            ESP_LOGW(TAG, "%s: the decoder failed part way", dec_path_.c_str());
            std::lock_guard<std::mutex> l(ring_mutex_);
            error_ = dec_path_;
        }
        if (dec_begins_ && dec_new_) fruitless_++;      /* not one sample */
        advance();
        return;
    }
    fruitless_ = 0;
    const int ch = info.channels;
    const size_t frames = static_cast<size_t>(n / ch);
    pend_.resize(frames * 2);
    pend_pos_ = 0;
    for (size_t i = 0; i < frames; i++) to_stereo(&block_[i * static_cast<size_t>(ch)], ch, &pend_[i * 2]);

    if (dec_new_ || static_cast<uint32_t>(info.sample_rate) != dec_rate_) {
        std::lock_guard<std::mutex> l(ring_mutex_);
        uint64_t base = dec_base_ms_;
        if (!dec_new_ && !segs_.empty()) {              /* the rate changed inside a file */
            const Segment& g = segs_.back();
            base = g.base_ms + (wpos_ - g.start) * 1000 / g.rate;
        }
        dec_rate_ = static_cast<uint32_t>(info.sample_rate);
        const bool begins = dec_new_ && dec_begins_;
        /* A track with nothing before it in the ring is heard from now;
         * one behind another when render() gets there. */
        if (!segs_.empty() && segs_.back().start == wpos_) segs_.pop_back();
        else if (!segs_.empty() && rpos_ == wpos_) segs_.clear();
        if (segs_.empty() && begins) tracks_++;
        segs_.push_back({wpos_, dec_rate_, base, dec_path_, dec_index_, dec_len_, begins});
        dec_new_ = false;
    }
}

/* What fits of the pending block. */
bool PlayerEngine::push() {
    bool was_empty;
    size_t n;
    {
        std::lock_guard<std::mutex> l(ring_mutex_);
        was_empty = rpos_ == wpos_;
        n = std::min(kRing - static_cast<size_t>(wpos_ - rpos_), (pend_.size() - pend_pos_) / 2);
        for (size_t done = 0; done < n;) {
            const size_t at = static_cast<size_t>(wpos_ & (kRing - 1));
            const size_t run = std::min(n - done, kRing - at);
            std::memcpy(&ring_[at * 2], &pend_[pend_pos_], run * 2 * sizeof(int16_t));
            pend_pos_ += run * 2;
            wpos_ += run;
            done += run;
        }
    }
    if (was_empty && n) wake();
    return n > 0;
}

} // namespace engine
