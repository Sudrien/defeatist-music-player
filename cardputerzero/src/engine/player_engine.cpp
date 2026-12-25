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
#include <memory>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "mpdqueue.h"
#include "netstream_curl.h"
#include "replaygain.h"
#include "simple_dec_av.h"

extern "C" {
#include "bufferplan.h"
#include "levelhist.h"
#include "netdec.h"
#include "netstream.h"
}

namespace engine {
namespace {

const char* TAG = "engine";

/* src: chosen. 2^20 frames: 24 s at 44.1 kHz, which is what the Tab5's
 * ring holds, and 5 s at 192. 4 MB. */
constexpr size_t kRing = size_t{1} << 20;
constexpr size_t kBlock = size_t{1} << 11;  /* src: chosen, 46 ms */

/* src: chosen. Pause, resume and a jump ramp over this rather than click. */
constexpr double kRampSec = 0.005;
constexpr double kGlideDbPerSec = 4;        /* src: chosen */
constexpr size_t kGains = 2000;             /* src: chosen, files remembered */

/* player.c XFADE_MIN_MS: less overlap than this is a cut with a smear on
 * it, and the plain join is cleaner. */
constexpr double kCrossfadeMinSec = 0.4;
/* src: chosen. What is left unmixed ahead of what is heard, so that it
 * does not run dry while the mix is decoded into the ring behind it. */
constexpr double kCrossfadeLeadSec = 0.5;
/* player.c XFADE_MATCH_MAX_DB, and the half dB under which it leaves
 * them be. */
constexpr double kMatchMaxDb = 6;
constexpr double kMatchMinDb = 0.5;
constexpr double kQuarterTurn = 1.5707963267948966;

/* Equal power, as player.c k_eqpower: the outgoing track at cos, the
 * incoming at sin, so that two unlike signals keep their loudness through
 * the middle rather than dipping 3 dB there. t from 0 to 1. */
double fade_out(double t) { return std::cos(t * kQuarterTurn); }
double fade_in(double t) { return std::sin(t * kQuarterTurn); }

std::string folder_of(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

/* player.c PREV_RUN_MS: a second Previous within this steps back. */
constexpr int64_t kPrevRunUs = 2500 * 1000;

/* A sample at the top of 32 bits. ReplayGain may have turned it up. */
int32_t scaled(double s, double g) {
    return static_cast<int32_t>(std::lrint(std::clamp(s * 65536.0 * g, -2147483648.0, 2147483647.0)));
}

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

PlayerEngine::PlayerEngine() : block_(DECODER_MAX_INT16), ring_(kRing * 2), blocks_(kRing / kBlock) {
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
    net::shutdown();
    playlist_clear();
}

/* ------------------------------------------------------------------ */
/* Controls                                                            */
/* ------------------------------------------------------------------ */

void PlayerEngine::send(Command c) {
    {
        std::lock_guard<std::mutex> l(cmd_mutex_);
        cmds_.push_back(std::move(c));
        asked_++;
    }
    cmd_cv_.notify_all();
}

/* Choosing something is asking to hear it, paused before or not
 * (player.c, choose_to_hear()); next, previous and seek stay paused. */
void PlayerEngine::open(const std::string& path, uint32_t at) {
    playing_ = true;
    send({Command::Open, path, static_cast<int>(at)});
}
void PlayerEngine::open_list(std::vector<std::string> paths, int index) {
    playing_ = true;
    Command c{Command::Open, {}, index};
    c.list = std::move(paths);
    send(std::move(c));
}
void PlayerEngine::open_station(const std::string& url, const std::string& name) {
    playing_ = true;
    send({Command::Station, url, 0, name});
}
void PlayerEngine::play_index(int index) {
    playing_ = true;
    send({Command::Index, {}, index});
}
std::shared_ptr<PlayerEngine::Edited> PlayerEngine::edit(Edit what, uint32_t id, int to, const std::string& path) {
    if (what == Edit::Play) playing_ = true;
    auto e = std::make_shared<Edited>();
    send({Command::List, path, to, {}, what, id, e});
    return e;
}
void PlayerEngine::next() { send({Command::Next, {}, 0}); }
void PlayerEngine::prev() { send({Command::Prev, {}, 0}); }
void PlayerEngine::seek(uint32_t sec) { send({Command::Seek, {}, static_cast<int>(std::min<uint32_t>(sec, INT32_MAX))}); }
void PlayerEngine::set_audio_track(const std::string& path, uint32_t id) {
    Command c{Command::Audio, path, 0};
    c.id = id;
    send(std::move(c));
}
void PlayerEngine::stop() { send({Command::Stop, {}, 0}); }

void PlayerEngine::set_paused(bool paused) {
    {
        std::lock_guard<std::mutex> l(cmd_mutex_);      /* run() waits on it, for a station */
        playing_ = !paused;
    }
    cmd_cv_.notify_all();
    wake();
}

void PlayerEngine::set_order(play_order_t order) { order_ = order; }

void PlayerEngine::set_track_gain(const std::string& path, float db) {
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (gains_.size() >= kGains) gains_.clear();
    const double g = std::pow(10, db / 20.0);
    gains_[path] = g;
    for (Segment& s : segs_) if (s.path == path) s.gain = g;
}

void PlayerEngine::set_volume(int percent) { volume_ = std::clamp(percent, 0, 100); }

void PlayerEngine::on_wake(std::function<void()> f) {
    std::lock_guard<std::mutex> l(wake_mutex_);
    wake_ = std::move(f);
}

void PlayerEngine::wake() {
    std::lock_guard<std::mutex> l(wake_mutex_);
    if (wake_) wake_();
}

LiveState PlayerEngine::live_state() const {        /* ring_mutex_ held */
    if (!filling_ && rpos_ != wpos_) return LiveState::Heard;
    const netstream_state_t n = netstream_state();
    if (!rebuffer_) return LiveState::Connecting;
    return n == NETSTREAM_RETRYING || n == NETSTREAM_CONNECTING ? LiveState::Reconnecting : LiveState::Buffering;
}

PlayerStatus PlayerEngine::status() const {
    PlayerStatus s;
    s.count = playlist_count();
    std::lock_guard<std::mutex> l(ring_mutex_);
    s.state = !active_ ? PlayState::Stopped : playing_ ? PlayState::Playing : PlayState::Paused;
    s.tracks = tracks_;
    s.underruns = underruns_;
    s.error = error_;
    if (live_shown_) {
        s.live = true;
        s.live_state = live_state();
        s.station = station_;
        s.title = title_;
        s.kbps = netstream_actual_kbps() ? netstream_actual_kbps() : netstream_declared_kbps();
    }
    if (!segs_.empty()) {
        const Segment& g = segs_.front();
        s.path = g.path;
        s.index = g.index;
        s.len_sec = g.len_sec;
        s.rate = g.rate;
        s.pos_ms = g.base_ms + (rpos_ - g.start) * 1000 / g.rate;
        if (segs_.back().path != g.path) s.ahead = segs_.back().path;
        if (const auto in = inside_.find(g.path); in != inside_.end()) {
            s.audio = in->second.audio;
            s.chapters = in->second.chapters;
        }
    } else if (active_) {       /* opened, and nothing decoded yet */
        s.path = opening_;
        s.index = opening_index_;
    }
    return s;
}

int PlayerEngine::reserve(uint8_t* out, int n, int ms) const {
    std::fill_n(out, n, uint8_t{0});
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (segs_.empty() || rpos_ == wpos_) return 0;
    const uint32_t rate = segs_.front().rate;
    for (int c = 0; c < n; c++) {
        const uint64_t a = rpos_ + uint64_t(c) * static_cast<uint64_t>(ms) * rate / 1000;
        const uint64_t b = std::min(wpos_, rpos_ + uint64_t(c + 1) * static_cast<uint64_t>(ms) * rate / 1000);
        int peak = 0;
        for (uint64_t k = a / kBlock; k * kBlock < b; k++) peak = std::max<int>(peak, blocks_[k % blocks_.size()]);
        if (a < b) out[c] = levelhist_peak_to_column(static_cast<int>(peak * track_gain_));
    }
    return static_cast<int>((wpos_ - rpos_) * 1000 / rate);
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
    return playing_ && wpos_ != rpos_ && !filling_;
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
    int peak = 0;
    if (!playing && rpos_ == wpos_) fade_ = 0;      /* whatever comes waits */

    const size_t dry = n;
    const bool wet = effects_.wanted(frames - n, rate);
    if (wet && wet_gain_.size() < frames) {
        wet_gain_.resize(frames);
        wet_.resize(frames * 2);
    }
    bool mono = false;
    const uint32_t turn = live_shown_ ? VARISPEED_UNITY : effects_.step();
    while (n < frames && !filling_ && rpos_ < wpos_ && segs_.front().rate == rate) {
        if (!playing && fade_ <= 0) break;
        uint64_t end = wpos_;
        /* A track starts at its gain. Anything else is heard changing. */
        const Segment& seg = segs_.front();
        const double want = replaygain_ ? seg.gain : 1;
        if (seg.begins && gain_at_ != seg.start && rpos_ == seg.start) track_gain_ = want;
        gain_at_ = seg.start;
        mono = seg.mono;
        const double glide = std::pow(10, kGlideDbPerSec / 20 / rate);
        if (segs_.size() > 1) end = std::min(end, segs_[1].start);
        while (n < frames && rpos_ < end) {
            /* As much as lies together in the ring; turned, as much as that
             * gives, and before a pause no more than will be heard. */
            size_t in = static_cast<size_t>(std::min<uint64_t>(end - rpos_, kRing - (rpos_ & (kRing - 1))));
            const int16_t* s = &ring_[(rpos_ & (kRing - 1)) * 2];
            size_t got = std::min(in, frames - n);
            const bool turned = turn != VARISPEED_UNITY || varispeed_active(&turning_);
            if (turned) {
                if (!varispeed_active(&turning_)) {     /* from the sound before it */
                    varispeed_reset(&turning_);
                    const int16_t* was = &ring_[((rpos_ - 1) & (kRing - 1)) * 2];
                    if (rpos_ > seg.start) std::copy_n(was, 2, turning_.win[0]);
                }
                if (turn == VARISPEED_UNITY) turning_.frac = 0;         /* less than a sample: the file again, and not between its samples */
                size_t most = frames - n;
                if (!playing) most = std::min(most, static_cast<size_t>(std::ceil(fade_ / step)) + 1);
                turned_.resize(std::max(turned_.size(), most * 2));
                got = varispeed_run(&turning_, turn, s, in, &in, turned_.data(), most);
                s = turned_.data();
            }
            size_t i = 0;
            bool silent = false;
            for (; i < got; i++, n++, s += 2) {
                if (playing) {
                    fade_ = std::min(1.0, fade_ + step);
                } else if ((fade_ = std::max(0.0, fade_ - step)) <= 0) {
                    silent = true;
                    break;
                }
                /* Not while going down to a pause: the sleep timer pauses at 0 and
                 * then puts the volume back. */
                if (playing) gain_ = gain_ < target ? std::min(target, gain_ + step) : std::max(target, gain_ - step);
                track_gain_ = track_gain_ < want ? std::min(want, track_gain_ * glide) : std::max(want, track_gain_ / glide);
                for (int c = 0; c < 2; c++) peak = std::max(peak, std::min(32768, static_cast<int>(std::abs(s[c]) * track_gain_)));
                if (wet) {
                    wet_gain_[n] = gain_ * fade_;
                    for (size_t c = 0; c < 2; c++) wet_[n * 2 + c] = static_cast<float>(s[c] * track_gain_);
                } else {
                    for (size_t c = 0; c < 2; c++) out[n * 2 + c] = scaled(s[c], gain_ * fade_ * track_gain_);
                }
            }
            rpos_ += turned ? in : i;
            if (silent) break;
        }
        while (segs_.size() > 1 && segs_[1].start <= rpos_) {
            segs_.pop_front();
            if (segs_.front().begins) tracks_++;
        }
    }
    if (wet && n > dry) {
        effects_.run(&wet_[dry * 2], n - dry, rate, mono, live_shown_);
        for (size_t i = dry * 2; i < n * 2; i++) out[i] = scaled(wet_[i], wet_gain_[i / 2]);
    }
    for (int was = peak_; was < peak && !peak_.compare_exchange_weak(was, peak);) {}
    if (n) dry_ = false;
    while (!titles_.empty() && titles_.front().first <= rpos_) {
        title_ = titles_.front().second;
        titles_.pop_front();
    }

    if (rpos_ == wpos_ && active_) {
        if (ended_) {
            active_ = false;
        } else if (playing && n < frames && !dry_ && !segs_.empty() && rpos_ > segs_.front().start) {
            dry_ = true;
            underruns_++;
            if (live_shown_) filling_ = rebuffer_ = true;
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
            if (c.edited) c.edited->over = true;
            answered_++;
            l.lock();
            continue;
        }
        if (live_ && !playing_) {
            l.unlock();
            drop_queued();
            close_decoder();
            l.lock();
            parked_ = true;
            continue;
        }
        if (parked_ && playing_) {
            l.unlock();
            start_station();
            l.lock();
            continue;
        }
        if (parked_) {
            cmd_cv_.wait(l, [this] { return quit_ || !cmds_.empty() || playing_; });
            continue;
        }
        const bool waiting = pend_pos_ < pend_.size();
        if (!waiting && ((!dec_ && !live_) || ended_)) {
            cmd_cv_.wait(l, [this] { return quit_ || !cmds_.empty(); });
            continue;
        }
        l.unlock();
        bool moved = true;
        if (waiting) moved = push();
        else if (live_) decode_live();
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
    if (live_) {
        netdec_close();
        netstream_stop();
    }
    live_ = parked_ = false;
}

/* With the audio track chosen for it, where it is a kind that has several, and
 * its chapters. */
decoder_t* PlayerEngine::open_decoder(const std::string& path) {
    uint32_t want = 0;
    if (decoder_is_mp4(path.c_str())) {
        if (const auto c = chosen_.find(path); c != chosen_.end()) want = c->second;
        else if (const auto rg = std::make_unique<replaygain_t>(); replaygain_load(path.c_str(), rg.get())) want = rg->audio_track.id;
    }
    decoder_t* d = decoder_open_track(path.c_str(), nullptr, want);
    const audiotrack_t* list = nullptr;
    auto a = std::make_shared<AudioTracks>();
    const int n = d ? decoder_audio_tracks(d, &list, &a->now, nullptr) : 0;
    if (n > 1) a->list.assign(list, list + n);
    if (a->now == want) a->chosen = want;
    Inside in;
    if (n > 1) in.audio = std::move(a);
    if (chapters_t* c = decoder_chapters(d)) in.chapters = std::shared_ptr<const chapters_t>(c, free);
    std::lock_guard<std::mutex> l(ring_mutex_);
    for (auto i = inside_.begin(); i != inside_.end();) {
        const bool here = std::any_of(segs_.begin(), segs_.end(), [&](const Segment& g) { return g.path == i->first; });
        i = here && i->first != path ? std::next(i) : inside_.erase(i);
    }
    if (in.audio || in.chapters) inside_[path] = std::move(in);
    return d;
}

/* Keep it, and go on in that track from the second this one is at. */
void PlayerEngine::choose_audio(const std::string& path, uint32_t id) {
    Segment h;
    bool more = false;
    if (live_ || parked_ || !heard(&h, &more) || h.path != path) return;
    const PlayerStatus s = status();
    if (!s.audio || s.audio->chosen == id) return;
    const auto t = std::find_if(s.audio->list.begin(), s.audio->list.end(), [id](const audiotrack_t& a) { return a.id == id; });
    if (id && t == s.audio->list.end()) return;
    const auto rg = std::make_unique<replaygain_t>();
    replaygain_load(path.c_str(), rg.get());
    replaygain_choose_track(rg.get(), id, id ? t->lang : "");
    if (replaygain_write(path.c_str(), rg.get()) == ESP_OK) chosen_.erase(path);
    else chosen_[path] = id;
    /* Its loudness was the other track's. */
    {
        std::lock_guard<std::mutex> l(ring_mutex_);
        gains_.erase(path);
    }
    seek_heard(static_cast<uint32_t>(s.pos_ms / 1000), true);
}

/* Open a track to be decoded next, after what is queued. */
bool PlayerEngine::start(const std::string& path, int index) {
    close_decoder();
    dec_ = open_decoder(path);
    if (!dec_) {
        ESP_LOGW(TAG, "%s will not open", path.c_str());
        std::lock_guard<std::mutex> l(ring_mutex_);
        error_ = path;
        return false;
    }
    /* What has been measured of it is known before its first sample. */
    bool known;
    {
        std::lock_guard<std::mutex> l(ring_mutex_);
        known = gains_.count(path);
    }
    const auto rg = std::make_unique<replaygain_t>();
    if (!known && replaygain_load(path.c_str(), rg.get()) && rg->loudness.present) set_track_gain(path, replaygain_gain_db(&rg->loudness));
    dec_path_ = path;
    dec_index_ = index;
    dec_base_ms_ = 0;
    dec_begins_ = dec_new_ = true;
    dec_len_ = decoder_duration_sec(dec_);
    std::lock_guard<std::mutex> l(ring_mutex_);
    active_ = true;
    ended_ = false;
    live_shown_ = filling_ = false;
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
    while (fruitless_ <= playlist_count() && playlist_next_copy(order_ == PLAY_ORDER_EAT ? PLAY_ORDER_ALL : order_.load(), path, sizeof path)) {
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

/* And on to `sec` in it, before any of it has been decoded. */
void PlayerEngine::jump_to(uint32_t sec, const std::string& path) {
    uint32_t cs = 0;
    if (!dec_ || dec_path_ != path || decoder_seek_sec_at_cs(dec_, sec, &cs) != ESP_OK) return;
    dec_base_ms_ = uint64_t{cs} * 10;
    dec_begins_ = false;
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
            const double g = gain_ * fade_ * track_gain_ * static_cast<double>(n - i) / static_cast<double>(n + 1);
            const int16_t* s = &ring_[((rpos_ + i) & (kRing - 1)) * 2];
            for (int c = 0; c < 2; c++) tail_.push_back(scaled(s[c], g));
        }
        fade_ = 0;
    } else {
        gain_ = volume_gain(volume_);       /* from silence: no ramp to hear */
    }
    rpos_ = wpos_;
    mix_to_ = 0;
    varispeed_reset(&turning_);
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
    /* Taken out of the list, it has left the gap that the cursor is on. */
    if (at < 0) return playlist_current() < 0;
    playlist_set_current(at);
    return true;
}

/* The decoder is seconds ahead, and may have begun what followed before the
 * change: that is taken back, and what follows now is decoded instead. */
void PlayerEngine::change_list(const Command& c) {
    char path[1024];
    const auto place = [](uint32_t id) { return id ? mpdq_find_id(id) : -1; };
    if (c.edit == Edit::Play) {
        playlist_lock();
        const int at = place(c.id);
        playlist_unlock();
        if (!playlist_path_copy(at, path, sizeof path)) return;
        jump(path, at);
        if (c.value > 0) jump_to(static_cast<uint32_t>(c.value), path);
        c.edited->ok = true;
        return;
    }

    const auto id_of = [](int index, const std::string& p) {
        char at[1024];
        return playlist_path_copy(index, at, sizeof at) && p == at ? mpdq_id(index) : 0;
    };
    const bool file = !live_ && !parked_;
    std::vector<uint32_t> ids;          /* of segs_ */
    const uint32_t dec_id = file ? id_of(dec_index_, dec_path_) : 0;
    size_t k = 1;                       /* the first that is not of what is heard */
    bool ahead = false, over = false;
    uint32_t heard_id = 0, next_id = 0;
    if (file) {
        std::lock_guard<std::mutex> l(ring_mutex_);
        for (const Segment& s : segs_) ids.push_back(id_of(s.index, s.path));
        while (k < segs_.size() && !segs_[k].begins) k++;
        over = active_ && ended_ && !segs_.empty();
        /* In the ring, or opened and nothing of it there yet. */
        ahead = active_ && !segs_.empty() && (k < segs_.size() || (dec_ && dec_begins_ && dec_new_));
        if (!ids.empty()) heard_id = ids[0];
        if (ahead) next_id = k < ids.size() ? ids[k] : dec_id;
        /* Where shuffle goes next does not hang on what is beside it. */
        if (!over && order_ == PLAY_ORDER_SHUFFLE && c.edit != Edit::Clear && c.edit != Edit::Shuffle && !(c.edit == Edit::Remove && c.id == next_id)) ahead = false;
        /* Nor is what follows another for one gone from before it. */
        if (c.edit == Edit::Remove && c.id != dec_id && std::find(ids.begin() + (ids.empty() ? 0 : 1), ids.end(), c.id) == ids.end()) ahead = over = false;
        if ((ahead || over) && k < segs_.size()) {
            /* What was mixed into the end of what is heard goes with it:
             * that end is not had back, and it stops where this began. */
            mix_to_ = 0;
            wpos_ = std::max(rpos_, segs_[k].start);
            segs_.erase(segs_.begin() + static_cast<long>(k), segs_.end());
            ids.resize(k);
        }
    }
    if (ahead || over) {
        pend_.clear();
        pend_pos_ = 0;
        close_decoder();
        /* The cursor back on what is heard, or if that is not in the list,
         * on what follows it. */
        if (heard_id || next_id) playlist_set_current(place(heard_id ? heard_id : next_id));
    }

    Edited& done = *c.edited;
    const auto added = [&](int at) {
        done.ok = at >= 0;
        if (done.ok) done.id = mpdq_id(at);
    };
    switch (c.edit) {
    case Edit::Add:     added(playlist_add(c.path.c_str(), c.value)); break;
    case Edit::AddNext:
        if (ahead && !heard_id && next_id) {
            const int at = playlist_add(c.path.c_str(), place(next_id));
            if (at >= 0) next_id = mpdq_id(at);
            added(at);
        } else {
            added(playlist_add_next(c.path.c_str()));
        }
        break;
    case Edit::Remove:  done.ok = playlist_remove(place(c.id)); break;
    case Edit::Move:    done.ok = playlist_move(place(c.id), std::min(c.value, std::max(0, playlist_count() - 1))); break;
    case Edit::Clear:   playlist_clear(); done.ok = true; break;
    case Edit::Shuffle: playlist_shuffle(); done.ok = true; break;
    default: break;
    }

    if (file) {
        dec_index_ = place(dec_id);
        std::lock_guard<std::mutex> l(ring_mutex_);
        opening_index_ = dec_index_;
        /* What was heard to its end since has gone from the front. */
        for (size_t i = 1; i <= segs_.size() && i <= ids.size(); i++) segs_[segs_.size() - i].index = place(ids[ids.size() - i]);
    }
    if (!ahead && !over) return;
    fruitless_ = 0;
    const int at = heard_id ? -1 : place(next_id);
    if (playlist_path_copy(at, path, sizeof path)) start_from(path, at);
    else advance();
}

void PlayerEngine::seek_heard(uint32_t sec, bool again) {
    Segment h;
    bool more = false;
    if (live_ || parked_ || !heard(&h, &more)) return;

    /* The decoder may be a track further on; then the one heard is opened
     * again, and what it was doing is given up only if the seek works.
     * `again`: opened anew in any case, for another of its audio tracks. */
    const bool ours = !again && dec_ && !more && dec_path_ == h.path;
    decoder_t* d = ours ? dec_ : open_decoder(h.path);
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
    if (again) h.gain = 1;
    active_ = true;
    /* Known at once, not when the first block has been decoded. */
    segs_.push_back({wpos_, h.rate, dec_base_ms_, h.path, h.index, h.len_sec, false, h.gain, h.mono});
}

void PlayerEngine::handle(const Command& c) {
    char path[1024];
    Segment h;
    bool more = false;
    const bool run_on = c.kind == Command::Prev && prev_at_us_ && esp_timer_get_time() - prev_at_us_ < kPrevRunUs;
    prev_at_us_ = 0;

    switch (c.kind) {
    case Command::Open: {
        if (!c.list.empty()) {
            playlist_clear();
            for (const auto& p : c.list) playlist_add(p.c_str(), -1);
            if (playlist_path_copy(c.value, path, sizeof path)) jump(path, c.value);
            break;
        }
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
        if (c.value > 0) jump_to(static_cast<uint32_t>(c.value), at >= 0 ? path : file);
        break;
    }
    case Command::Station:
        drop_queued();
        close_decoder();
        live_url_ = c.path;
        live_name_ = c.name;
        start_station();
        break;
    case Command::Index:
        if (playlist_path_copy(c.value, path, sizeof path)) jump(path, c.value);
        break;
    case Command::Next: {
        if (live_ || parked_ || !heard(&h, &more)) break;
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
        if (live_ || parked_ || !heard(&h, &more)) break;
        if (run_on && locate(h) && playlist_current() > 0) {
            const int at = playlist_current() - 1;
            if (playlist_path_copy(at, path, sizeof path)) jump(path, at);
        } else {
            seek_heard(0);
        }
        prev_at_us_ = esp_timer_get_time();
        break;
    case Command::List: change_list(c); break;
    case Command::Seek:
        seek_heard(static_cast<uint32_t>(c.value));
        break;
    case Command::Audio: choose_audio(c.path, c.id); break;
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
        const bool nothing = dec_begins_ && dec_new_;       /* not one sample */
        if (n < 0 || nothing) {
            ESP_LOGW(TAG, "%s: %s", dec_path_.c_str(), nothing ? "nothing here to decode" : "the decoder failed part way");
            std::lock_guard<std::mutex> l(ring_mutex_);
            error_ = dec_path_;
        }
        if (nothing) fruitless_++;
        advance();
        return;
    }
    fruitless_ = 0;
    queue_block(n, info.channels, static_cast<uint32_t>(info.sample_rate));
}

/* `n` samples of block_, to be pushed; a segment of their own if they are a
 * track's first, or at another rate than the last. */
void PlayerEngine::queue_block(int n, int ch, uint32_t rate) {
    const size_t frames = static_cast<size_t>(n / ch);
    pend_.resize(frames * 2);
    pend_pos_ = 0;
    for (size_t i = 0; i < frames; i++) to_stereo(&block_[i * static_cast<size_t>(ch)], ch, &pend_[i * 2]);

    if (dec_new_ || rate != dec_rate_) {
        std::lock_guard<std::mutex> l(ring_mutex_);
        uint64_t base = dec_base_ms_;
        if (!dec_new_ && !segs_.empty()) {              /* the rate changed inside a file */
            const Segment& g = segs_.back();
            base = g.base_ms + (wpos_ - g.start) * 1000 / g.rate;
        }
        dec_rate_ = rate;
        const bool begins = dec_new_ && dec_begins_;
        /* A track with nothing before it in the ring is heard from now;
         * one behind another when render() gets there. */
        if (!segs_.empty() && segs_.back().start == wpos_) segs_.pop_back();
        else if (!segs_.empty() && rpos_ == wpos_) segs_.clear();
        if (segs_.empty() && begins) tracks_++;
        const auto known = gains_.find(dec_path_);
        const double gain = known == gains_.end() ? 1 : known->second;
        if (begins) overlap(rate, gain);
        segs_.push_back({wpos_, dec_rate_, base, dec_path_, dec_index_, dec_len_, begins, gain, ch == 1});
        dec_new_ = false;
    }
}

/* A track begins behind another in the ring: whether it is crossfaded into
 * it, and if so where its samples go. ring_mutex_ held.
 *
 * The decoder is seconds ahead, so the end of the one before is still in
 * the ring, not yet heard, and wpos_ goes back over it, to no nearer what
 * is heard than kCrossfadeLeadSec. Less than the
 * setting if less of it is left -- a seek near its end, or the cursor's
 * pressing on -- and none if that is less than kCrossfadeMinSec. Not for
 * a station, a jump (the ring is empty then), or the same file again. A
 * change of rate has no resampler to cross, so is dip()'s. */
void PlayerEngine::overlap(uint32_t rate, double gain) {
    mix_to_ = 0;
    mix_dip_ = false;
    const int sec = crossfade_;
    if (!sec || live_ || segs_.empty()) return;
    const Segment& was = segs_.back();
    if (was.start >= wpos_ || was.path == dec_path_) return;
    if (!crossfade_album_ && folder_of(was.path) == folder_of(dec_path_)) return;
    if (was.rate != rate) return dip(was, rate, sec);
    const uint64_t from = std::max(rpos_ + static_cast<uint64_t>(kCrossfadeLeadSec * rate), was.start + 1);
    uint64_t n = std::min<uint64_t>(uint64_t{rate} * static_cast<uint64_t>(sec), wpos_ > from ? wpos_ - from : 0);
    /* A track shorter than that would end inside the mix, and the rest of
     * the one before with it. Half of it, at most. */
    if (dec_len_) n = std::min<uint64_t>(n, uint64_t{dec_len_} * rate / 2);
    if (n < kCrossfadeMinSec * rate) return;
    wpos_ -= n;
    mix_from_ = wpos_;
    mix_to_ = wpos_ + n;
    mix_ratio_ = replaygain_ && gain > 0 ? was.gain / gain : 1;
    match(was);
    ESP_LOGI(TAG, "crossfade: %u ms", static_cast<unsigned>(n * 1000 / rate));
}

/* player.c xfade_match(): with ReplayGain off, two tracks are as loud as
 * they were made, which a cut does not show and three seconds of both
 * together do -- a quiet one under a loud one sounds as if it had not
 * begun. So for the overlap only, the louder is brought down to the
 * quieter, by no more than kMatchMaxDb, and never the other up. Each is
 * itself again as the mix ends: the outgoing is gone by then, and the
 * incoming steps back, as on the Tab5.
 *
 * From what each has measured, which set_track_gain() has as its gain to
 * the reference: two gains' difference is the two loudnesses'. Either not
 * measured and neither is touched. With ReplayGain on both are at the
 * reference already, or one is unmeasured: nothing to do either way.
 * ring_mutex_ held. */
void PlayerEngine::match(const Segment& was) {
    mix_in_ = 1;
    if (replaygain_) return;
    const auto a = gains_.find(was.path), b = gains_.find(dec_path_);
    if (a == gains_.end() || b == gains_.end() || a->second <= 0 || b->second <= 0) return;
    /* + the incoming louder. */
    const double diff = std::clamp(20 * std::log10(a->second / b->second), -kMatchMaxDb, kMatchMaxDb);
    if (std::abs(diff) < kMatchMinDb) return;
    const double down = std::pow(10, -std::abs(diff) / 20);
    if (diff > 0) mix_in_ = down;
    else mix_ratio_ *= down;
    ESP_LOGI(TAG, "crossfade: %s down %.1f dB", diff > 0 ? "in" : "out", std::abs(diff));
}

/* THE RATE-CHANGE DIP (player.c): not an overlap, which would play one
 * rate at the other's for its length, but the outgoing track down to
 * silence over half the crossfade, at its end, and the incoming up from it
 * over the other half. The two never sound together, so the output's
 * reopening at the new rate falls in the silence between. Linear, as a
 * fade with nothing on its other side is (player.c fade_apply()).
 *
 * The down half is done to the ring at once, being there already; less if
 * less is left, as overlap()'s. The up half is push()'s, as the incoming
 * track comes, the same length in time at its own rate. Either too short
 * to be worth it and there is neither. ring_mutex_ held. */
void PlayerEngine::dip(const Segment& was, uint32_t rate, int sec) {
    const double half = sec / 2.0;
    const uint64_t from = std::max(rpos_ + static_cast<uint64_t>(kCrossfadeLeadSec * was.rate), was.start + 1);
    const uint64_t down = std::min<uint64_t>(static_cast<uint64_t>(half * was.rate), wpos_ > from ? wpos_ - from : 0);
    uint64_t up = static_cast<uint64_t>(half * rate);
    if (dec_len_) up = std::min<uint64_t>(up, uint64_t{dec_len_} * rate / 2);
    if (down < kCrossfadeMinSec / 2 * was.rate || up < kCrossfadeMinSec / 2 * rate) return;
    const uint64_t at = wpos_ - down;
    for (uint64_t i = 0; i < down; i++) {
        const double g = static_cast<double>(down - 1 - i) / static_cast<double>(down);
        int16_t* f = &ring_[((at + i) & (kRing - 1)) * 2];
        for (int c = 0; c < 2; c++) f[c] = static_cast<int16_t>(std::lrint(f[c] * g));
    }
    mix_dip_ = true;
    mix_from_ = wpos_;
    mix_to_ = wpos_ + up;
    ESP_LOGI(TAG, "crossfade, %u Hz to %u: %u ms down, %u up", static_cast<unsigned>(was.rate), static_cast<unsigned>(rate),
             static_cast<unsigned>(down * 1000 / was.rate), static_cast<unsigned>(up * 1000 / rate));
}

/* ------------------------------------------------------------------ */
/* A station                                                           */
/* ------------------------------------------------------------------ */

void PlayerEngine::start_station() {
    close_decoder();
    dec_path_ = live_url_;
    dec_index_ = -1;
    dec_base_ms_ = 0;
    dec_len_ = 0;
    dec_begins_ = dec_new_ = true;
    simple_dec_av_live([](const uint8_t* p, size_t n, void* me) { static_cast<PlayerEngine*>(me)->on_comments(p, n); }, this);
    live_ = netdec_open() && netstream_play(live_url_.c_str(), live_name_.c_str());
    if (!live_) netdec_close();
    std::lock_guard<std::mutex> l(ring_mutex_);
    active_ = live_;
    ended_ = rebuffer_ = false;
    live_shown_ = filling_ = true;
    station_ = live_name_;
    title_.clear();
    titles_.clear();
    opening_ = live_url_;
    opening_index_ = -1;
    error_ = live_ ? "" : live_url_;
}

/* An Ogg station's title, which is in the stream: "ARTIST=", "TITLE=". */
void PlayerEngine::on_comments(const uint8_t* p, size_t n) {
    const auto u32 = [&](size_t at) { return p[at] | p[at + 1] << 8 | p[at + 2] << 16 | static_cast<uint32_t>(p[at + 3]) << 24; };
    std::string artist, title;
    size_t at = 0;
    if (n < 8 || u32(0) > n - 8) return;
    at = 4 + u32(0);
    uint32_t count = u32(at);
    at += 4;
    for (; count && n - at >= 4; count--) {
        const size_t len = u32(at);
        at += 4;
        if (len > n - at) break;
        std::string c(reinterpret_cast<const char*>(p + at), len);
        at += len;
        for (size_t i = 0; i < c.size() && c[i] != '='; i++) c[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(c[i])));
        if (c.compare(0, 7, "ARTIST=") == 0 && artist.empty()) artist = c.substr(7);
        if (c.compare(0, 6, "TITLE=") == 0 && title.empty()) title = c.substr(6);
    }
    if (title.empty()) return;
    queue_title(artist.empty() ? title : artist + " - " + title);
}

void PlayerEngine::queue_title(const std::string& t) {
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (t == (titles_.empty() ? title_ : titles_.back().second)) return;
    if (rpos_ == wpos_) title_ = t;
    else titles_.emplace_back(wpos_, t);
}

void PlayerEngine::decode_live() {
    netdec_info_t info{};
    const int n = netdec_read(block_.data(), static_cast<int>(block_.size()), &info);
    if (netstream_has_title()) {
        char t[NETSTREAM_TITLE_MAX];
        netstream_title(t, sizeof t);
        queue_title(t);
    }
    if (n > 0) {
        char s[NETSTREAM_NAME_MAX];
        netstream_name(s, sizeof s);
        {
            std::lock_guard<std::mutex> l(ring_mutex_);
            station_ = s;
        }
        queue_block(n, info.channels, static_cast<uint32_t>(info.sample_rate));
        return;
    }
    /* The bytes before a drop have all been decoded: on to those after. */
    if (n == 0 && net::next_body()) {
        netdec_reconnect();
        return;
    }
    if (n == 0 && !net::ended()) return;

    /* Not a station at all, given up, or over: what is queued is played. */
    const bool failed = n < 0 || netstream_state() == NETSTREAM_FAILED;
    if (failed) ESP_LOGW(TAG, "%s: %s", live_url_.c_str(), n < 0 ? "nothing here to decode" : net::failure().c_str());
    close_decoder();
    std::lock_guard<std::mutex> l(ring_mutex_);
    if (failed) error_ = live_url_;
    ended_ = true;
    filling_ = false;
    if (rpos_ == wpos_) active_ = false;
}

/* What fits of the pending block. */
bool PlayerEngine::push() {
    bool was_empty;
    size_t n;
    bool filled = false;
    {
        std::lock_guard<std::mutex> l(ring_mutex_);
        was_empty = rpos_ == wpos_;
        n = std::min(kRing - static_cast<size_t>(wpos_ - rpos_), (pend_.size() - pend_pos_) / 2);
        for (size_t done = 0; done < n;) {
            const size_t at = static_cast<size_t>(wpos_ & (kRing - 1));
            const size_t run = std::min(n - done, kBlock - at % kBlock);
            int16_t* to = &ring_[at * 2];
            const int16_t* from = &pend_[pend_pos_];
            if (wpos_ < mix_to_ && wpos_ + run > mix_from_) {
                const double len = static_cast<double>(mix_to_ - mix_from_);
                for (size_t i = 0; i < run; i++) {
                    const uint64_t p = wpos_ + i;
                    if (p < mix_from_ || p >= mix_to_) {
                        std::copy_n(&from[i * 2], 2, &to[i * 2]);
                        continue;
                    }
                    const double t = static_cast<double>(p - mix_from_) / len;
                    if (mix_dip_) {
                        for (size_t c = 0; c < 2; c++) to[i * 2 + c] = static_cast<int16_t>(std::lrint(from[i * 2 + c] * t));
                        continue;
                    }
                    const double o = fade_out(t) * mix_ratio_, g = fade_in(t) * mix_in_;
                    for (size_t c = 0; c < 2; c++) {
                        const long v = std::lrint(to[i * 2 + c] * o + from[i * 2 + c] * g);
                        to[i * 2 + c] = static_cast<int16_t>(std::clamp(v, -32768L, 32767L));
                    }
                }
            } else {
                std::memcpy(to, from, run * 2 * sizeof(int16_t));
            }
            int peak = at % kBlock ? blocks_[at / kBlock] : 0;
            for (size_t i = 0; i < run * 2; i++) peak = std::max(peak, std::abs(static_cast<int>(to[i])));
            blocks_[at / kBlock] = static_cast<uint16_t>(peak);
            pend_pos_ += run * 2;
            wpos_ += run;
            done += run;
        }
        if (filling_ && dec_rate_ && wpos_ - rpos_ >= uint64_t{dec_rate_} * (rebuffer_ ? BUFPLAN_RESUME_MS : BUFPLAN_START_MIN_MS) / 1000) {
            filling_ = false;
            filled = true;
        }
    }
    if ((was_empty && n) || filled) wake();
    return n > 0;
}

} // namespace engine
