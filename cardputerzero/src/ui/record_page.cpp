/* SPDX-License-Identifier: MIT */
#include "record_page.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include "style.h"
#include "widgets.h"
#include "tr.h"

namespace ui {
namespace {

constexpr int kSide = 120;              /* the cover's */
constexpr uint32_t kMicrophone = 0xe02a2a;      /* ui.c's C_REC_MIC */

double round_box(double x, double y, double cx, double cy, double w, double h, double r) {     /* how far outside */
    const double dx = std::max(std::abs(x - cx) - w / 2 + r, 0.0), dy = std::max(std::abs(y - cy) - h / 2 + r, 0.0);
    return std::hypot(dx, dy) - r;
}

/* ui_show_rec_art()'s microphone, in its proportions: a capsule in a
 * cradle, a stem and a base; or the slash over it, and in `cut` the gap
 * round that. */
struct Art { std::array<uint8_t, kSide * kSide> mic, cut, slash; };
const Art& art() {
    static const Art all = [] {
        Art a;
        constexpr double s = kSide, cx = s / 2, cw = s * .24, ch = s * .40, top = s * .14, t = s * .04;
        constexpr double cradle = top + ch - cw / 2, R = cw / 2 + s * .09, foot = cradle + R + s * .10;
        const auto mic = [&](double x, double y) {
            const double ring = std::hypot(x - cx, y - cradle);
            return round_box(x, y, cx, top + ch / 2, cw, ch, cw / 2) < 0 || (y > cradle && ring < R && ring > R - t) ||
                   (std::abs(x - cx) < t / 2 && y > cradle + R - 1 && y < foot + 1) || round_box(x, y, cx, foot + t / 2, s * .28, t, t / 2) < 0;
        };
        const double ax = cx - R, ay = top, bx = cx + R, by = foot + t;
        const auto off = [&](double x, double y) {
            const double u = std::clamp(((x - ax) * (bx - ax) + (y - ay) * (by - ay)) / ((bx - ax) * (bx - ax) + (by - ay) * (by - ay)), 0.0, 1.0);
            return std::hypot(x - ax - u * (bx - ax), y - ay - u * (by - ay));
        };
        for (int y = 0; y < kSide; y++) for (int x = 0; x < kSide; x++) {
            int m = 0, c = 0, l = 0;
            for (int k = 0; k < 16; k++) {
                const double px = x + (k % 4 + .5) / 4, py = y + (k / 4 + .5) / 4, d = off(px, py);
                const bool in = mic(px, py);
                m += in;
                c += in && d > t * 1.6;
                l += d < t * .7;
            }
            const auto at = static_cast<size_t>(y * kSide + x);
            a.mic[at] = static_cast<uint8_t>(m * 255 / 16);
            a.cut[at] = static_cast<uint8_t>(c * 255 / 16);
            a.slash[at] = static_cast<uint8_t>(l * 255 / 16);
        }
        return a;
    }();
    return all;
}

const lv_image_dsc_t* mask(int which) {
    static std::array<lv_image_dsc_t, 3> d = [] {
        std::array<lv_image_dsc_t, 3> v;
        const std::array<const uint8_t*, 3> from = {art().mic.data(), art().cut.data(), art().slash.data()};
        for (size_t i = 0; i < 3; i++) {
            describe(v[i], kSide, kSide, from[i]);
            v[i].header.cf = LV_COLOR_FORMAT_A8;
            v[i].header.stride = kSide;
            v[i].data_size = kSide * kSide;
        }
        return v;
    }();
    return &d[static_cast<size_t>(which)];
}

std::string clock_text(uint64_t sec) {
    char b[32];
    if (sec >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", unsigned(sec / 3600), unsigned(sec / 60 % 60), unsigned(sec % 60));
    else std::snprintf(b, sizeof b, "%u:%02u", unsigned(sec / 60), unsigned(sec % 60));
    return b;
}

} // namespace

RecordPage::RecordPage(lv_obj_t* parent) {
    page_ = box(parent, 0, 0, kWidth, kContentHeight, kBlack);
    lv_obj_t* frame = box(page_, 2, 2, kSide, kSide, kCard);
    const auto picture = [&](int which, uint32_t colour) {
        lv_obj_t* o = lv_image_create(frame);
        lv_image_set_src(o, mask(which));
        lv_obj_set_style_image_recolor(o, lv_color_hex(colour), 0);
        lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
        return o;
    };
    mic_ = picture(0, kBorder);
    slash_ = picture(2, kHead);
    bar_ = std::make_unique<LevelBar>(page_);
    pill_ = pill(page_);
    gone_ = label(page_, 12, kText);
    lv_obj_set_pos(gone_, kBarX, 56);
    left_ = label(page_, 12, kDim);
    const auto line = [&](int size, uint32_t colour, int y) {
        lv_obj_t* l = label(page_, size, colour);
        lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_size(l, kBarW, lv_font_get_line_height(font(size)));
        lv_obj_set_pos(l, kBarX, y);
        return l;
    };
    title_ = line(14, kText, 70);
    detail_ = line(12, kText, 89);
    file_ = line(12, kDim, 105);
    show(false);
}

void RecordPage::show(bool on) {
    shown_ = on;
    visible(page_, on);
}

void RecordPage::hear(platform::AudioRecord& record) {
    const platform::RecordStatus s = record.status();
    const int peak = record.take_peak();
    /* By the clock, so that silence is as wide as it was long. */
    const uint32_t ms = std::min<uint32_t>(lv_tick_elaps(heard_at_), LEVELHIST_SPAN_MS);
    heard_at_ = lv_tick_get();
    if (s.open) levelhist_push(&history_, peak, static_cast<int>(ms));
    else if (!record.busy()) levelhist_reset(&history_);
    red_ms_ = s.recording ? std::min<uint32_t>(red_ms_ + ms, LEVELHIST_SPAN_MS) : 0;
    if (!shown_) return;
    bar_->clear();
    if (s.open) bar_->levels(history_, levels_x_, LEVELHIST_NOW_COLUMN - static_cast<int>(red_ms_ / LEVELHIST_BUCKET_MS), nullptr, 0);
    bar_->done();
}

void RecordPage::refresh(const platform::RecordStatus& s, bool playing) {
    if (!shown_) return;
    const bool muted = s.open && s.silent, none = s.looked && !s.inputs;
    lv_image_set_src(mic_, mask(muted ? 1 : 0));
    lv_obj_set_style_image_recolor(mic_, lv_color_hex(s.recording ? kMicrophone : kFuture), 0);
    visible(slash_, muted);
    visible(pill_, s.open);
    levels_x_ = set_pill(pill_, muted ? _("MUTED") : _("REC"), s.recording ? kPast : kFuture);

    set_text(gone_, s.open ? clock_text(s.recording ? s.ms / 1000 : 0) : "");
    lv_obj_set_style_text_color(gone_, lv_color_hex(s.recording ? kText : kDim), 0);
    char b[96] = "";
    if (s.open) {
        const unsigned hours = static_cast<unsigned>(std::min<uint64_t>(s.room_s / 3600, 9999));
        if (hours) std::snprintf(b, sizeof b, _("room for %u h"), hours);
        else std::snprintf(b, sizeof b, _("room for %u min"), static_cast<unsigned>(s.room_s / 60));
    }
    set_text(left_, b);
    lv_obj_set_style_text_color(left_, lv_color_hex(s.open && s.room_s < 600 ? kWarn : kDim), 0);
    lv_obj_align(left_, LV_ALIGN_TOP_RIGHT, kBarX + kBarW - kWidth, 56);

    const std::string from = s.kind == platform::InputKind::BuiltIn ? _("Built-in microphone")
                           : s.kind == platform::InputKind::Jack    ? _("Microphone on the jack")
                           : s.kind == platform::InputKind::Usb     ? s.name
                           : s.kind == platform::InputKind::Default ? _("The system's microphone")
                                                                    : "";
    set_text(title_, playing && !s.recording ? _("It pauses what is playing.") : none ? _("No microphone or line in was found.") : from);
    lv_obj_set_style_text_color(title_, lv_color_hex(none && !playing ? kWarn : kText), 0);

    std::string detail;
    const bool lost = s.recording && s.lost_ms;
    if (s.failed) {
        detail = _("It would not open.");
    } else if (lost) {
        std::snprintf(b, sizeof b, _("%u ms were lost"), static_cast<unsigned>(s.lost_ms));
        detail = b;
    } else if (s.open) {
        std::snprintf(b, sizeof b, "%g kHz, %u bit, ", s.rate / 1000.0, s.bits);
        detail = b + std::string(s.channels == 2 ? _("stereo") : _("mono"));
        if (s.recording) {
            std::snprintf(b, sizeof b, "  %.1f MB", static_cast<double>(s.bytes) / 1e6);
            detail += b;
        }
    }
    set_text(detail_, detail);
    lv_obj_set_style_text_color(detail_, lv_color_hex(s.failed || lost ? kWarn : kText), 0);
    set_text(file_, s.recording ? s.path.substr(s.path.rfind('/') + 1) : none && !playing ? "" : _("Enter: record"));
}

} // namespace ui
