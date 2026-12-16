/* SPDX-License-Identifier: MIT */
#include "playback_page.h"

#include <algorithm>
#include <cmath>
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
constexpr int kBarX = kX + 20, kBarW = kWidth - 10 - kBarX, kBarY = 108;
constexpr uint32_t kAhead = 0x53677c, kMeter = 0x33cc55;
constexpr uint32_t kColumnMs = 250;             /* src: levelhist.h */
constexpr double kFloorDb = -48;                /* src: chosen, the meters' left end */
constexpr double kFallDb = 1.5;                 /* a twentieth of a second's: 30 dB/s */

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

    strip_ = lv_image_create(page_);
    lv_obj_set_pos(strip_, kX, 2);
    describe(strip_image_, kStripW, kStripH, strip_px_.data());
    gone_ = label(page_, 12, kText);
    lv_obj_set_pos(gone_, kX, 35);
    state_ = label(page_, 12, kDim);
    left_ = label(page_, 12, kDim);
    const auto line = [&](int size, uint32_t colour, int y) {
        lv_obj_t* l = label(page_, size, colour);
        lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_size(l, kStripW, lv_font_get_line_height(font(size)));
        lv_obj_set_pos(l, kX, y);
        return l;
    };
    title_ = line(14, kText, 49);
    artist_ = line(12, kDim, 68);
    album_ = line(12, kDim, 84);

    speaker_ = label(page_, 12, kDim);
    lv_obj_set_style_text_font(speaker_, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(speaker_, kX, kBarY - 6);
    box(page_, kBarX, kBarY, kBarW, 2, kBorder);
    track_ = box(page_, kBarX, kBarY, 0, 2, kRed);
    for (int i = 0; i < 2; i++) {
        const int y = kBarY + (i ? 6 : -6);
        box(page_, kBarX, y, kBarW, 2, kCard);
        meters_[static_cast<size_t>(i)] = box(page_, kBarX, y, 0, 2, kMeter);
    }
    knob_ = box(page_, 0, kBarY - 3, 8, 8, kText);
    lv_obj_set_style_radius(knob_, 4, 0);
    show(false);
}

void PlaybackPage::show(bool on) {
    shown_ = on;
    visible(page_, on);
}

void PlaybackPage::forget(const std::string& path) {
    path_ = path;
    heard_.fill(0);
    last_ = -1;
}

void PlaybackPage::hear(const engine::PlayerStatus& s, const std::array<int, 2>& peaks) {
    const bool on = s.state != PlayState::Stopped;
    /* The same file again, after its end, is a new strip too. */
    if (on && (s.path != path_ || (s.tracks != tracks_ && s.pos_ms < 1000))) {
        const bool other = s.path != path_;
        forget(s.path);
        if (other) {
            wave_.clear();
            info_ = s.live ? app::TrackInfo{} : app::info_from_name(s.path);
            visible(art_, false);
            if (!s.live) reader_.want(s.path);
        }
    }
    tracks_ = s.tracks;
    const bool sounding = s.state == PlayState::Playing && (!s.live || s.live_state == LiveState::Heard);
    const uint8_t level = static_cast<uint8_t>(std::min(255, std::max(peaks[0], peaks[1]) >> 7));
    const uint64_t len = uint64_t{s.len_sec} * 1000;
    int now = -1;
    if (on && !s.live && len) {
        now = static_cast<int>(std::min<uint64_t>(kStripW - 1, s.pos_ms * kStripW / len));
        if (sounding) {
            /* A short track passes several columns at a time. */
            const bool on_from = last_ >= 0 && last_ < now && now - last_ <= 1 + static_cast<int>(200 * kStripW / len);
            for (int x = on_from ? last_ + 1 : now; x <= now; x++) heard_[static_cast<size_t>(x)] = std::max(heard_[static_cast<size_t>(x)], level);
        }
    } else if (sounding) {
        if (lv_tick_elaps(moved_at_) >= kColumnMs) {
            moved_at_ = lv_tick_get();
            std::copy(heard_.begin() + 1, heard_.end(), heard_.begin());
            heard_.back() = 0;
        }
        heard_.back() = std::max(heard_.back(), level);
    }
    last_ = now;

    for (size_t i = 0; i < 2; i++) {
        const double db = sounding && peaks[i] > 0 ? 20 * std::log10(peaks[i] / 32768.0) : -120;
        meter_db_[i] = std::max(db, meter_db_[i] - kFallDb);
    }
    if (!shown_) return;
    draw_strip(now, on);
    draw_meters(volume_, muted_);
}

void PlaybackPage::set_wave(const std::vector<uint8_t>& levels) {
    if (levels.empty()) return;
    wave_.resize(kStripW);
    for (size_t x = 0; x < kStripW; x++) {
        const size_t a = x * levels.size() / kStripW, b = std::max(a + 1, (x + 1) * levels.size() / kStripW);
        wave_[x] = *std::max_element(levels.begin() + static_cast<std::ptrdiff_t>(a), levels.begin() + static_cast<std::ptrdiff_t>(b));
    }
}

void PlaybackPage::draw_strip(int now, bool on) {
    const int played = !on ? 0 : now < 0 ? kStripW : now;
    for (int x = 0; x < kStripW; x++) {
        const int level = on && !wave_.empty() ? wave_[static_cast<size_t>(x)] : heard_[static_cast<size_t>(x)];
        const int h = std::max(1, level * kStripH / 255);
        const uint32_t colour = x == now ? 0xffffff : x < played ? kRed : kAhead;
        for (int y = 0; y < kStripH; y++) {
            strip_px_[static_cast<size_t>(y * kStripW + x)] = x == now || kStripH - y <= h ? colour : kBlack;
        }
    }
    if (!lv_image_get_src(strip_)) lv_image_set_src(strip_, &strip_image_);
    lv_obj_invalidate(strip_);
}

/* What goes out: the level, less what the volume takes, half a decibel a
 * step (player_engine.cpp). */
void PlaybackPage::draw_meters(int volume, bool muted) {
    for (size_t i = 0; i < 2; i++) {
        const double db = muted || !volume ? kFloorDb : meter_db_[i] + (volume - 100) * 0.5;
        const double part = std::clamp((db - kFloorDb) / -kFloorDb, 0.0, 1.0);
        const int w = static_cast<int>(std::lrint(part * kBarW));
        if (lv_obj_get_style_width(meters_[i], LV_PART_MAIN) != w) lv_obj_set_width(meters_[i], w);
    }
}

void PlaybackPage::refresh(const engine::PlayerStatus& s, const Around& a) {
    volume_ = a.volume;
    muted_ = a.muted;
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
    std::string title, artist, album, state;
    bool warn = false;
    if (s.live) {
        title = s.title.empty() ? (s.station.empty() ? s.path : s.station) : s.title;
        if (!s.title.empty()) artist = s.station;
        if (s.kbps) album = std::to_string(s.kbps) + " kbit/s";
        if (!on) {
            artist = _("No signal");
            warn = true;
        } else if (s.state == PlayState::Playing && s.live_state != LiveState::Heard) {
            artist = s.live_state == LiveState::Connecting ? _("Connecting")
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

    state = s.state == PlayState::Paused ? LV_SYMBOL_PAUSE : "";
    if (!a.sleep.empty()) state += (state.empty() ? "" : "  ") + std::string(LV_SYMBOL_EYE_CLOSE " ") + a.sleep;
    set_text(gone_, on ? clock_text(s.pos_ms / 1000) : "");
    set_text(left_, on && s.len_sec ? "-" + clock_text(s.len_sec - std::min<uint64_t>(s.len_sec, s.pos_ms / 1000)) : "");
    set_text(state_, state);
    lv_obj_align(left_, LV_ALIGN_TOP_RIGHT, kX + kStripW - kWidth, 35);
    lv_obj_align(state_, LV_ALIGN_TOP_LEFT, 0, 35);
    lv_obj_update_layout(state_);
    lv_obj_set_x(state_, kX + (kStripW - lv_obj_get_width(state_)) / 2);

    const int w = kBarW * a.volume / 100;
    set_text(speaker_, a.muted ? LV_SYMBOL_MUTE : a.volume > 50 ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_VOLUME_MID);
    lv_obj_set_width(track_, w);
    lv_obj_set_style_bg_color(track_, lv_color_hex(a.muted ? kBorder : kRed), 0);
    lv_obj_set_x(knob_, kBarX + w - 4);
}

} // namespace ui
