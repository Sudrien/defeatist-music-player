/* SPDX-License-Identifier: MIT */
#include "playback_page.h"

#include <algorithm>
#include <cstdio>

#include "style.h"
#include "widgets.h"
#include "tr.h"

namespace ui {
namespace {

using app::TrackInfoReader;
using engine::LiveState;
using engine::PlayState;

constexpr int kX = 130;                         /* right of the cover */
/* ui.c's C_WAVE_PAST, C_WAVE_FUTURE, C_PLAYHEAD, C_TRACK and C_RG. */
constexpr uint32_t kPast = 0xd13b2c, kFuture = 0x6e6e6e, kHead = 0xffffff, kGroove = 0x3a3a3a, kMeasuring = 0xe8c030;
/* LVGL draws over XRGB by its fourth byte all the same. */
constexpr uint32_t kOpaque = 0xff000000;

std::string clock_text(uint64_t sec) {
    char b[32];
    if (sec >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", unsigned(sec / 3600), unsigned(sec / 60 % 60), unsigned(sec % 60));
    else std::snprintf(b, sizeof b, "%u:%02u", unsigned(sec / 60), unsigned(sec % 60));
    return b;
}

void describe(lv_image_dsc_t& d, int w, int h, const void* px) {
    d = {};
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_XRGB8888;
    d.header.w = static_cast<uint16_t>(w);
    d.header.h = static_cast<uint16_t>(h);
    d.header.stride = static_cast<uint16_t>(w * 4);
    d.data_size = static_cast<uint32_t>(w * h * 4);
    d.data = static_cast<const uint8_t*>(px);
}

} // namespace

PlaybackPage::PlaybackPage(lv_obj_t* parent) {
    constexpr int side = TrackInfoReader::kSide;
    page_ = box(parent, 0, kTitleHeight, kWidth, kContentHeight, kBlack);
    lv_obj_t* frame = box(page_, 2, 2, side, side, kCard);
    kind_ = label(frame, 28, kBorder);
    lv_obj_center(kind_);
    art_ = lv_image_create(frame);
    lv_obj_center(art_);

    bar_ = lv_image_create(page_);
    lv_obj_set_pos(bar_, kX, 2);
    describe(bar_image_, kBarW, kBarTall, px_.data());
    listening_ = label(page_, 12, kMeasuring);
    live_ = label(page_, 12, kBlack);
    lv_obj_set_style_bg_color(live_, lv_color_hex(kPast), 0);
    lv_obj_set_style_bg_opa(live_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(live_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(live_, 6, 0);
    lv_obj_set_style_pad_ver(live_, 1, 0);
    status_ = label(page_, 12, kText);
    gone_ = label(page_, 12, kText);
    lv_obj_set_pos(gone_, kX, 56);
    state_ = label(page_, 12, kDim);
    left_ = label(page_, 12, kDim);
    const auto line = [&](int size, uint32_t colour, int y) {
        lv_obj_t* l = label(page_, size, colour);
        lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_size(l, kBarW, lv_font_get_line_height(font(size)));
        lv_obj_set_pos(l, kX, y);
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
        if (!s.live) reader_.want(s.path);
    }
    /* By the clock, so that silence is as wide as it was long. */
    const uint32_t ms = lv_tick_elaps(heard_at_);
    heard_at_ = lv_tick_get();
    if (on && s.live) levelhist_push(&history_, peak, static_cast<int>(std::min<uint32_t>(ms, LEVELHIST_SPAN_MS)));

    if (!shown_) return;
    px_.fill(kOpaque | kBlack);
    if (on && s.live) {
        if (s.state == PlayState::Paused || s.live_state == LiveState::Heard) draw_station(engine);
    } else if (on) {
        draw_file(s);
    }
    if (!lv_image_get_src(bar_)) lv_image_set_src(bar_, &bar_image_);
    lv_obj_invalidate(bar_);
}

/* Up from the line everything stands on. */
void PlaybackPage::column(int x, int h, uint32_t colour) {
    for (int y = kBarH - h; y < kBarH; y++) px_[static_cast<size_t>(y * kBarW + x)] = kOpaque | colour;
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
        for (int x = 0; x < kBarW; x++) column(x, 3, kGroove);
        return;
    }
    const int split = static_cast<int>(std::min<uint64_t>(kBarW - 1, s.pos_ms * kBarW / (uint64_t{s.len_sec} * 1000)));
    for (int x = 0; x < kBarW; x++) {
        if (wave_.empty()) column(x, kBarH, kFuture);
        else column(x, wave_[static_cast<size_t>(x)], x < split ? kPast : kFuture);
    }
    for (int x = std::max(0, split - 1); x <= split; x++) {
        for (int y = 0; y < kBarTall; y++) px_[static_cast<size_t>(y * kBarW + x)] = kOpaque | kHead;
    }
}

/* draw_level_strip(). There are more columns than pixels: the loudest of
 * those that share one. */
void PlaybackPage::draw_station(const engine::PlayerEngine& engine) {
    std::array<uint8_t, LEVELHIST_COLUMNS> past;
    std::array<uint8_t, LEVELHIST_AHEAD_COLUMNS> next;
    levelhist_read(&history_, past.data());
    const int ms = engine.reserve(next.data(), LEVELHIST_AHEAD_COLUMNS, LEVELHIST_BUCKET_MS);
    const int ahead = levelhist_ahead_columns(ms);
    const int w = kBarW - levels_x_;
    const int mark = levels_x_ + LEVELHIST_NOW_COLUMN * w / LEVELHIST_COLUMNS;
    const auto high = [](int v) { return v ? std::max(1, v * kBarH / 255) : 0; };
    for (int i = 0; i < LEVELHIST_NOW_COLUMN; i++) {
        const int x = levels_x_ + i * w / LEVELHIST_COLUMNS, h = high(past[static_cast<size_t>(LEVELHIST_HISTORY_OFFSET + i)]);
        column(x, h, kPast);
    }
    for (int i = 0; i < ahead; i++) {
        const int x = levels_x_ + (LEVELHIST_NOW_COLUMN + 1 + i) * w / LEVELHIST_COLUMNS;
        if (x < kBarW) column(x, high(next[static_cast<size_t>(i)]), kFuture);
    }
    for (int x = mark; x < mark + 2; x++) column(x, kBarH, kHead);
    if (levelhist_ahead_clipped(ms)) for (int x = kBarW - 2; x < kBarW; x++) column(x, kBarH, kFuture);
}

void PlaybackPage::refresh(const engine::PlayerStatus& s, const Around& a) {
    if (app::TrackInfo t; reader_.take(t) && t.path == path_) {
        info_ = std::move(t);
        if (info_.w) {
            describe(art_image_, info_.w, info_.h, info_.bgrx.data());
            lv_image_set_src(art_, &art_image_);
            lv_obj_invalidate(art_);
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
    set_text(live_, _("LIVE"));
    lv_obj_update_layout(live_);
    lv_obj_set_pos(live_, kX, 2 + (kBarH - lv_obj_get_height(live_)) / 2);
    levels_x_ = lv_obj_get_width(live_) + 8;
    set_text(status_, status);
    lv_obj_set_pos(status_, kX + levels_x_, 2 + (kBarH - lv_font_get_line_height(font(12))) / 2);
    const bool listening = on && a.measuring && wave_.empty() && s.len_sec;
    set_text(listening_, listening ? _("ReplayGain is listening…") : "");
    lv_obj_set_pos(listening_, kX + 6, 2 + (kBarH - lv_font_get_line_height(font(12))) / 2);

    const auto also = [&](const std::string& t) { state += (state.empty() ? "" : "  ") + t; };
    if (s.state == PlayState::Paused) also(LV_SYMBOL_PAUSE);
    if (a.muted) also(LV_SYMBOL_MUTE);
    if (!a.sleep.empty()) also(LV_SYMBOL_EYE_CLOSE " " + a.sleep);
    const bool timed = on && !s.live;
    set_text(gone_, timed ? clock_text(s.pos_ms / 1000) : "");
    set_text(left_, timed && s.len_sec ? "-" + clock_text(s.len_sec - std::min<uint64_t>(s.len_sec, s.pos_ms / 1000)) : "");
    set_text(state_, state);
    lv_obj_align(left_, LV_ALIGN_TOP_RIGHT, kX + kBarW - kWidth, 56);
    lv_obj_update_layout(state_);
    lv_obj_set_pos(state_, kX + (kBarW - lv_obj_get_width(state_)) / 2, 56);
}

} // namespace ui
