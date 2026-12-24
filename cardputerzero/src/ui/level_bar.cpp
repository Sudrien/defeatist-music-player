/* SPDX-License-Identifier: MIT */
#include "level_bar.h"

#include <algorithm>

#include "style.h"
#include "widgets.h"

namespace ui {
namespace {
/* LVGL draws over XRGB by its fourth byte all the same. */
constexpr uint32_t kOpaque = 0xff000000;
} // namespace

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

LevelBar::LevelBar(lv_obj_t* parent) : image_(lv_image_create(parent)) {
    lv_obj_set_pos(image_, kBarX, 2);
    describe(dsc_, kBarW, kBarTall, px_.data());
    dsc_.header.cf = LV_COLOR_FORMAT_ARGB8888;
}

void LevelBar::clear() { px_.fill(0); }         /* what is under it shows */

void LevelBar::column(int x, int h, uint32_t colour) {
    for (int y = kBarH - h; y < kBarH; y++) px_[static_cast<size_t>(y * kBarW + x)] = kOpaque | colour;
}

void LevelBar::mark(int at) {
    for (int x = std::max(0, at); x <= std::min(kBarW - 1, at + 1); x++) {
        for (int y = 0; y < kBarTall; y++) px_[static_cast<size_t>(y * kBarW + x)] = kOpaque | kHead;
    }
}

void LevelBar::gap(int x) {
    for (int y = 0; y < kBarH; y++) px_[static_cast<size_t>(y * kBarW + x)] = 0;
}

/* There are more columns than pixels: the loudest of those that share one. */
void LevelBar::levels(const levelhist_t& history, int left, int grey, const uint8_t* next, int ms) {
    std::array<uint8_t, LEVELHIST_COLUMNS> past;
    levelhist_read(&history, past.data());
    const int ahead = next ? levelhist_ahead_columns(ms) : 0;
    const int w = kBarW - left;
    const auto high = [](int v) { return v ? std::max(1, v * kBarH / 255) : 0; };
    for (int i = 0; i < LEVELHIST_NOW_COLUMN; i++) {
        column(left + i * w / LEVELHIST_COLUMNS, high(past[static_cast<size_t>(LEVELHIST_HISTORY_OFFSET + i)]), i < grey ? kFuture : kPast);
    }
    for (int i = 0; i < ahead; i++) {
        const int x = left + (LEVELHIST_NOW_COLUMN + 1 + i) * w / LEVELHIST_COLUMNS;
        if (x < kBarW) column(x, high(next[i]), kFuture);
    }
    const int now = left + LEVELHIST_NOW_COLUMN * w / LEVELHIST_COLUMNS;
    for (int x = now; x < now + 2; x++) column(x, kBarH, kHead);
    if (next && levelhist_ahead_clipped(ms)) for (int x = kBarW - 2; x < kBarW; x++) column(x, kBarH, kFuture);
}

void LevelBar::done() {
    if (!lv_image_get_src(image_)) lv_image_set_src(image_, &dsc_);
    lv_obj_invalidate(image_);
}

lv_obj_t* pill(lv_obj_t* parent) {
    lv_obj_t* p = label(parent, 12, kBlack);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(p, 6, 0);
    lv_obj_set_style_pad_ver(p, 1, 0);
    return p;
}

int set_pill(lv_obj_t* p, const char* word, uint32_t colour) {
    lv_obj_set_style_bg_color(p, lv_color_hex(colour), 0);
    set_text(p, word);
    lv_obj_update_layout(p);
    lv_obj_set_pos(p, kBarX, 2 + (kBarH - lv_obj_get_height(p)) / 2);
    return lv_obj_get_width(p) + 8;
}

} // namespace ui
