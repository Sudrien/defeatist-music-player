/* SPDX-License-Identifier: MIT */
#include "record_page.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "style.h"
#include "widgets.h"
#include "tr.h"

namespace ui {
namespace {

constexpr int kX = 12, kBarW = kWidth - 2 * kX, kBarY = 42;
constexpr float kFloor = -60.f;         /* dBFS, the bar's left end */

float along(float peak) {
    return peak <= 0.001f ? 0.f : std::clamp(1.f - 20.f * std::log10(peak) / kFloor, 0.f, 1.f);
}

uint32_t colour(float at) { return at > 1.f + 3.f / kFloor ? kRed : at > 1.f + 12.f / kFloor ? kWarn : kLit; }

} // namespace

RecordPage::RecordPage(lv_obj_t* parent) {
    page_ = box(parent, 0, 0, kWidth, kContentHeight, kBlack);
    dot_ = box(page_, kX, 12, 12, 12, kRed);
    lv_obj_set_style_radius(dot_, LV_RADIUS_CIRCLE, 0);
    time_ = label(page_, 28, kText);
    lv_obj_set_pos(time_, kX + 20, 18 - lv_font_get_line_height(font(28)) / 2);
    hint_ = label(page_, 14, kDim);
    for (auto& b : bars_) {
        b.groove = box(page_, kX, kBarY, kBarW, 8, kCard);
        b.fill = box(b.groove, 0, 0, 1, 8, kLit);
        b.top = box(b.groove, 0, 0, 2, 8, kText);
    }
    const auto line = [&](int size, uint32_t c, int y) {
        lv_obj_t* l = label(page_, size, c);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_size(l, kBarW, lv_font_get_line_height(font(size)));
        lv_obj_set_pos(l, kX, y);
        return l;
    };
    input_ = line(14, kText, 64);
    detail_ = line(12, kDim, 84);
    file_ = line(12, kDim, 102);
    show(false);
}

void RecordPage::show(bool on) {
    shown_ = on;
    visible(page_, on);
}

/* Up at once, and down by the whole bar in 1.5 s; the highest stays for a
 * second and a half. */
void RecordPage::level(platform::AudioRecord& record) {
    if (!shown_) return;
    float peaks[2];
    record.take_peaks(peaks);
    for (size_t k = 0; k < 2; k++) {
        Bar& b = bars_[k];
        const float to = along(peaks[k]);
        b.now = std::max(to, b.now - 0.034f);
        if (b.now >= b.held || lv_tick_elaps(b.held_at) > 1500) {
            b.held = b.now;
            b.held_at = lv_tick_get();
        }
        const int w = static_cast<int>(b.now * kBarW);
        visible(b.fill, w > 0);
        lv_obj_set_width(b.fill, std::max(1, w));
        lv_obj_set_style_bg_color(b.fill, lv_color_hex(colour(b.now)), 0);
        visible(b.top, b.held > 0);
        lv_obj_set_x(b.top, std::min(kBarW - 2, static_cast<int>(b.held * kBarW)));
        lv_obj_set_style_bg_color(b.top, lv_color_hex(colour(b.held)), 0);
    }
}

void RecordPage::refresh(const platform::RecordStatus& s, bool playing) {
    if (!shown_) return;
    const bool stereo = s.open && s.channels == 2;
    if (stereo != stereo_) {
        stereo_ = stereo;
        visible(bars_[1].groove, stereo);
        lv_obj_set_height(bars_[0].groove, stereo ? 8 : 18);
        lv_obj_set_height(bars_[0].fill, stereo ? 8 : 18);
        lv_obj_set_height(bars_[0].top, stereo ? 8 : 18);
        lv_obj_set_y(bars_[1].groove, kBarY + 10);
    }
    const uint64_t sec = s.recording ? s.ms / 1000 : 0;
    char b[96];
    std::snprintf(b, sizeof b, "%u:%02u:%02u", unsigned(sec / 3600), unsigned(sec / 60 % 60), unsigned(sec % 60));
    set_text(time_, b);
    lv_obj_set_style_text_color(time_, lv_color_hex(s.recording ? kText : kDim), 0);
    lv_obj_set_style_bg_color(dot_, lv_color_hex(s.recording ? kRed : kBorder), 0);
    set_text(hint_, s.recording ? _("Enter: stop") : _("Enter: record"));
    lv_obj_align(hint_, LV_ALIGN_TOP_RIGHT, -kX, 10);

    const bool none = s.looked && !s.inputs;
    std::string from = s.kind == platform::InputKind::BuiltIn ? _("Built-in microphone")
                     : s.kind == platform::InputKind::Jack    ? _("Microphone on the jack")
                     : s.kind == platform::InputKind::Usb     ? "USB, " + s.name
                     : s.kind == platform::InputKind::Default ? _("The system's microphone")
                                                              : "";
    if (playing && !s.recording) from = _("It pauses what is playing.");
    else if (none) from = _("No microphone or line in was found.");
    set_text(input_, from);
    lv_obj_set_style_text_color(input_, lv_color_hex(none && !playing ? kWarn : kText), 0);

    std::string detail;
    if (s.failed) {
        detail = _("It would not open.");
    } else if (s.open) {
        std::snprintf(b, sizeof b, "FLAC, %g kHz, %u bit, ", s.rate / 1000.0, s.bits);
        detail = b + std::string(s.channels == 2 ? _("stereo") : _("mono"));
        const unsigned hours = static_cast<unsigned>(std::min<uint64_t>(s.room_s / 3600, 9999));
        if (hours) std::snprintf(b, sizeof b, _("room for %u h"), hours);
        else std::snprintf(b, sizeof b, _("room for %u min"), static_cast<unsigned>(s.room_s / 60));
        detail += "   " + std::string(b);
    }
    set_text(detail_, detail);
    lv_obj_set_style_text_color(detail_, lv_color_hex(s.failed || (s.open && s.room_s < 600) ? kWarn : kDim), 0);

    std::string file = s.path.substr(s.path.rfind('/') + 1);
    if (s.lost_ms && s.recording) {
        std::snprintf(b, sizeof b, _("%u ms were lost"), static_cast<unsigned>(s.lost_ms));
        file = b;
    }
    set_text(file_, file);
    lv_obj_set_style_text_color(file_, lv_color_hex(s.lost_ms && s.recording ? kWarn : kDim), 0);
}

} // namespace ui
