/* SPDX-License-Identifier: MIT */
#include "playback_page.h"

#include <algorithm>
#include <cmath>
#include <array>
#include <cstdio>

#include "style.h"
#include "widgets.h"
#include "turned.h"
#include "tr.h"

namespace ui {
namespace {

using app::TrackInfoReader;
using engine::LiveState;
using engine::PlayState;

constexpr uint32_t kMeasuring = 0xe8c030;       /* ui.c's C_RG */

std::string clock_text(uint64_t sec) {
    char b[32];
    if (sec >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", unsigned(sec / 3600), unsigned(sec / 60 % 60), unsigned(sec % 60));
    else std::snprintf(b, sizeof b, "%u:%02u", unsigned(sec / 60), unsigned(sec % 60));
    return b;
}

} // namespace

PlaybackPage::PlaybackPage(lv_obj_t* parent) {
    constexpr int side = TrackInfoReader::kSide;
    page_ = box(parent, 0, kTitleHeight, kWidth, kContentHeight, kBlack);
    spun_ = lv_image_create(page_);         /* first: everything else is over it */
    spun_px_.resize(size_t{kSpunW} * kSpunH);
    describe(spun_image_, kSpunW, kSpunH, spun_px_.data());
    spun_image_.header.cf = LV_COLOR_FORMAT_ARGB8888;
    lv_image_set_src(spun_, &spun_image_);
    visible(spun_, false);
    lv_obj_t* frame = frame_ = box(page_, 2, 2, side, side, kCard);
    kind_ = label(frame, 28, kBorder);
    lv_obj_center(kind_);
    art_ = lv_image_create(frame);
    lv_obj_center(art_);

    bar_ = std::make_unique<LevelBar>(page_);
    listening_ = label(page_, 12, kMeasuring);
    live_ = pill(page_);
    status_ = label(page_, 12, kText);
    gone_ = label(page_, 12, kText);
    lv_obj_set_pos(gone_, kBarX, 56);
    state_ = label(page_, 12, kDim);
    left_ = label(page_, 12, kDim);
    const auto line = [&](int size, uint32_t colour, int y) {
        lv_obj_t* l = label(page_, size, colour);
        lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_size(l, kBarW, lv_font_get_line_height(font(size)));
        lv_obj_set_pos(l, kBarX, y);
        return l;
    };
    title_ = line(14, kText, 70);
    artist_ = line(12, kDim, 89);
    album_ = line(12, kDim, 105);
    show(false);
}

void PlaybackPage::show(bool on) {
    shown_ = on;
    visible(page_, on);
}

void PlaybackPage::hear(engine::PlayerEngine& engine) {
    const engine::PlayerStatus s = engine.status();
    const bool on = s.state != PlayState::Stopped;
    const int peak = engine.take_peak();
    if (on && s.path != path_) {
        path_ = s.path;
        wave_.clear();
        levelhist_reset(&history_);
        info_ = s.live ? app::TrackInfo{} : app::info_from_name(s.path);
        visible(art_, false);
        angle_ = 0;
        if (!s.live) reader_.want(s.path);
    }
    /* By the clock, so that silence is as wide as it was long. */
    const uint32_t ms = lv_tick_elaps(heard_at_);
    heard_at_ = lv_tick_get();
    if (on && s.live) levelhist_push(&history_, peak, static_cast<int>(std::min<uint32_t>(ms, LEVELHIST_SPAN_MS)));

    if (!shown_) return;
    bar_->clear();
    if (on && s.live) {
        if (s.state == PlayState::Paused || s.live_state == LiveState::Heard) draw_station(engine);
    } else if (on) {
        draw_file(s);
    }
    bar_->done();
    spin(s, ms, engine.effects().step() / 65536.0);
}

/* Slower than a record, to be looked at, but faster and slower as 9 has it;
 * and it comes to its speed, and to rest, as a deck does. */
void PlaybackPage::spin(const engine::PlayerStatus& s, uint32_t ms, double speed) {
    constexpr double kDegPerSec = 20, kRunUpMs = 700;       /* src: chosen */
    const bool cover = spinning_ && s.state != PlayState::Stopped && !s.live && info_.w;
    visible(spun_, cover);
    visible(frame_, !cover);
    if (!cover) {
        spun_new_ = true;
        angle_ = turning_ = 0;
        return;
    }
    const double by = ms / kRunUpMs;
    turning_ = s.state == PlayState::Playing ? std::min(1.0, turning_ + by) : std::max(0.0, turning_ - by);
    if (turning_ <= 0 && !spun_new_) return;
    angle_ = std::fmod(angle_ + kDegPerSec * speed * turning_ * std::min<uint32_t>(ms, 200) / 1000, 360);
    spun_new_ = false;
    constexpr int middle = 2 + TrackInfoReader::kSide / 2;
    turned(reinterpret_cast<const uint32_t*>(info_.bgrx.data()), info_.w, info_.h, angle_, spun_px_.data(), kSpunW, kSpunH,
           middle + (info_.w & 1) / 2.0, middle + (info_.h & 1) / 2.0);
    /* Darker where the words are, so that a bright corner does not hide them. */
    constexpr int from = kBarX - 12, to = kBarX - 2;
    for (int x = from; x < kSpunW; x++) {
        const uint32_t keep = static_cast<uint32_t>(256 - 170 * std::min(x - from, to - from) / (to - from));
        for (int y = 0; y < kSpunH; y++) {
            uint32_t& px = spun_px_[static_cast<size_t>(y * kSpunW + x)];
            px = ((px >> 24) * keep >> 8) << 24 | (px & 0xffffff);
        }
    }
    lv_obj_invalidate(spun_);
}

/* waveform_set() and waveform_draw_bar(): from the track's own quietest to
 * its loudest, silence apart, and never less than the bar's fourteenth. */
void PlaybackPage::set_wave(const std::vector<uint8_t>& levels) {
    constexpr int least = kBarH * 5 / 72;
    int lo = 255, hi = 0;
    for (const uint8_t v : levels) {
        if (!v) continue;
        lo = std::min<int>(lo, v);
        hi = std::max<int>(hi, v);
    }
    if (levels.empty()) return;
    if (hi <= lo) lo = 0, hi = 255;
    wave_.resize(kBarW);
    for (size_t x = 0; x < kBarW; x++) {
        const size_t a = x * levels.size() / kBarW, b = std::max(a + 1, (x + 1) * levels.size() / kBarW);
        int v = 0;
        for (size_t i = a; i < b; i++) v = std::max<int>(v, levels[i]);
        wave_[x] = static_cast<uint8_t>(std::clamp(least + (v - lo) * (kBarH - least) / (hi - lo), least, kBarH));
    }
}

void PlaybackPage::draw_file(const engine::PlayerStatus& s) {
    if (!s.len_sec) {
        for (int x = 0; x < kBarW; x++) bar_->column(x, 3, kGroove);
        return;
    }
    const int split = static_cast<int>(std::min<uint64_t>(kBarW - 1, s.pos_ms * kBarW / (uint64_t{s.len_sec} * 1000)));
    for (int x = 0; x < kBarW; x++) {
        if (wave_.empty()) bar_->column(x, kBarH, kFuture);
        else bar_->column(x, wave_[static_cast<size_t>(x)], x < split ? kPast : kFuture);
    }
    /* Where the chapters start, unless they are too close to be told apart. */
    if (s.chapters && s.chapters->n <= kBarW / 6) {
        for (int i = 0; i < s.chapters->n; i++) {
            const uint64_t x = uint64_t{s.chapters->c[i].ms} * kBarW / (uint64_t{s.len_sec} * 1000);
            if (x > 0 && x < kBarW) bar_->gap(static_cast<int>(x));
        }
    }
    bar_->mark(split - 1);
}

void PlaybackPage::draw_station(const engine::PlayerEngine& engine) {
    std::array<uint8_t, LEVELHIST_AHEAD_COLUMNS> next;
    const int ms = engine.reserve(next.data(), LEVELHIST_AHEAD_COLUMNS, LEVELHIST_BUCKET_MS);
    bar_->levels(history_, levels_x_, 0, next.data(), ms);
}

void PlaybackPage::refresh(const engine::PlayerStatus& s, const Around& a) {
    if (app::TrackInfo t; reader_.take(t) && t.path == path_) {
        info_ = std::move(t);
        if (info_.w) {
            describe(art_image_, info_.w, info_.h, info_.bgrx.data());
            lv_image_set_src(art_, &art_image_);
            lv_obj_invalidate(art_);
            spun_new_ = true;
        }
    }
    if (!shown_) return;

    const bool on = s.state != PlayState::Stopped;
    std::string title, artist, album, state, status;
    bool warn = false;
    if (s.live) {
        title = s.title.empty() ? (s.station.empty() ? s.path : s.station) : s.title;
        if (!s.title.empty()) artist = s.station;
        if (s.kbps) album = std::to_string(s.kbps) + " kbit/s";
        if (!on) status = _("No signal");
        else if (s.state == PlayState::Playing && s.live_state != LiveState::Heard) {
            status = s.live_state == LiveState::Connecting ? _("Connecting")
                   : s.live_state == LiveState::Buffering  ? _("Buffering") : _("Reconnecting");
        }
    } else if (!on && !s.error.empty()) {
        title = s.error.substr(s.error.rfind('/') + 1);
        artist = _("Would not play");
        warn = true;
    } else if (!on) {
        title = a.last.empty() ? _("Nothing playing") : a.last.find('/') == std::string::npos ? a.last : app::info_from_name(a.last).title;
    } else {
        title = info_.title;
        artist = info_.artist;
        album = info_.album;
        const auto* c = s.chapters.get();
        if (const int at = chapters_at(c, static_cast<uint32_t>(s.pos_ms)); at >= 0)
            album = std::to_string(at + 1) + "/" + std::to_string(c->n) + (c->c[at].title[0] ? "  " : "") + c->c[at].title;
    }
    set_text(title_, title);
    set_text(artist_, artist);
    lv_obj_set_style_text_color(artist_, lv_color_hex(warn ? kWarn : kText), 0);
    set_text(album_, album);
    set_text(kind_, !on ? "" : s.live ? LV_SYMBOL_AUDIO : info_.kind);
    visible(art_, on && !s.live && info_.w);

    /* Its bar's words: LIVE where a wave would start, and what is the matter;
     * or why a file's has no shape yet. */
    visible(live_, s.live);
    levels_x_ = set_pill(live_, _("LIVE"), kPast);
    set_text(status_, status);
    lv_obj_set_pos(status_, kBarX + levels_x_, 2 + (kBarH - lv_font_get_line_height(font(12))) / 2);
    const bool listening = on && a.measuring && wave_.empty() && s.len_sec;
    set_text(listening_, listening ? _("ReplayGain is listening…") : "");
    lv_obj_set_pos(listening_, kBarX + 6, 2 + (kBarH - lv_font_get_line_height(font(12))) / 2);

    const auto also = [&](const std::string& t) { state += (state.empty() ? "" : "  ") + t; };
    if (s.state == PlayState::Paused) also(LV_SYMBOL_PAUSE);
    if (a.muted) also(LV_SYMBOL_MUTE);
    if (!a.sleep.empty()) also(LV_SYMBOL_EYE_CLOSE " " + a.sleep);
    const bool timed = on && !s.live;
    set_text(gone_, timed ? clock_text(s.pos_ms / 1000) : "");
    set_text(left_, timed && s.len_sec ? "-" + clock_text(s.len_sec - std::min<uint64_t>(s.len_sec, s.pos_ms / 1000)) : "");
    set_text(state_, state);
    lv_obj_align(left_, LV_ALIGN_TOP_RIGHT, kBarX + kBarW - kWidth, 56);
    lv_obj_update_layout(state_);
    lv_obj_set_pos(state_, kBarX + (kBarW - lv_obj_get_width(state_)) / 2, 56);
}

} // namespace ui
