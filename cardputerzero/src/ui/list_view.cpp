/* SPDX-License-Identifier: MIT */
#include "list_view.h"

#include <algorithm>
#include <cstdio>

#include "fonts.h"
#include "shared_start.h"
#include "style.h"
#include "tr.h"

namespace ui {
namespace {
constexpr int kRow = 20;
}

ListView::ListView(lv_obj_t* parent, int height) {
    for (int i = 0; i < height / kRow; i++) {
        Line l{};
        l.box = lv_obj_create(parent);
        lv_obj_remove_style_all(l.box);
        lv_obj_set_size(l.box, kWidth, kRow);
        lv_obj_set_pos(l.box, 0, i * kRow);
        lv_obj_set_style_bg_color(l.box, lv_color_hex(kChosen), 0);
        lv_obj_remove_flag(l.box, LV_OBJ_FLAG_SCROLLABLE);
        l.value = lv_label_create(l.box);
        lv_obj_set_style_text_font(l.value, font(12), 0);
        lv_obj_align(l.value, LV_ALIGN_RIGHT_MID, -8, 0);
        l.text = lv_label_create(l.box);
        lv_obj_set_style_text_font(l.text, font(14), 0);
        lv_obj_align(l.text, LV_ALIGN_LEFT_MID, 8, 0);
        lines_.push_back(l);
    }
    start_ = lv_label_create(parent);
    lv_obj_set_style_text_font(start_, font(12), 0);
    lv_obj_set_style_text_color(start_, lv_color_hex(kDim), 0);
    lv_label_set_long_mode(start_, LV_LABEL_LONG_DOT);
    lv_obj_set_size(start_, kWidth - 16, lv_font_get_line_height(font(12)));
    lv_obj_set_pos(start_, 8, (kRow - lv_font_get_line_height(font(12))) / 2);
    note_ = lv_label_create(parent);
    lv_obj_set_width(note_, kWidth - 32);
    lv_obj_set_style_text_font(note_, font(14), 0);
    lv_obj_set_style_text_color(note_, lv_color_hex(kDim), 0);
    lv_obj_set_style_text_align(note_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(note_, LV_ALIGN_TOP_MID, 0, 28);
    draw();
}

void ListView::set_rows(std::vector<Row> rows) {
    rows_ = std::move(rows);
    std::vector<const std::string*> names;
    for (const auto& r : rows_) if (r.name) names.push_back(&r.text);
    shared_ = shared_start(names);
    if (shared_) {
        char t[512];
        std::snprintf(t, sizeof t, _("all start with  %s"), names.front()->substr(0, std::min<size_t>(shared_, 200)).c_str());
        if (said_ != t) lv_label_set_text(start_, (said_ = t).c_str());
        lv_obj_remove_flag(start_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(start_, LV_OBJ_FLAG_HIDDEN);
    }
    select(selected_);
}

void ListView::select(int i) {
    const int n = static_cast<int>(rows_.size()), show = page();
    selected_ = std::clamp(i, 0, std::max(0, n - 1));
    top_ = std::clamp(top_, selected_ - show + 1, selected_);
    top_ = std::clamp(top_, 0, std::max(0, n - show));
    draw();
}

void ListView::draw() {
    const size_t down = shared_ ? 1 : 0;
    for (size_t k = 0; k < lines_.size(); k++) {
        const Line& l = lines_[k];
        const size_t i = static_cast<size_t>(top_) + k - down;
        if (k < down || i >= rows_.size()) {
            lv_obj_add_flag(l.box, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const Row& r = rows_[i];
        const std::string text = r.name ? r.text.substr(shared_) : r.text;
        const bool chosen = static_cast<int>(i) == selected_;
        lv_obj_remove_flag(l.box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(l.box, chosen ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(l.text, lv_color_hex(r.lit ? kLit : kText), 0);
        lv_obj_set_style_text_color(l.value, lv_color_hex(r.lit ? kLit : kDim), 0);
        /* Only what changed: setting a text again starts its scroll over. */
        if (r.value != lv_label_get_text(l.value)) lv_label_set_text(l.value, r.value.c_str());
        lv_obj_update_layout(l.value);
        lv_obj_set_width(l.text, kWidth - 16 - (r.value.empty() ? 0 : lv_obj_get_width(l.value) + 10));
        /* A name too long goes past, when chosen, and is cut otherwise. */
        const auto mode = chosen ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT;
        if (lv_label_get_long_mode(l.text) != mode) {
            lv_label_set_long_mode(l.text, mode);
            lv_label_set_text(l.text, text.c_str());
        }
        if (mode == LV_LABEL_LONG_DOT || text != lv_label_get_text(l.text)) lv_label_set_text(l.text, text.c_str());
        lv_obj_set_height(l.text, lv_font_get_line_height(font(14)));
    }
    if (rows_.empty()) lv_label_set_text(note_, empty_.c_str());
    if (rows_.empty()) lv_obj_remove_flag(note_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(note_, LV_OBJ_FLAG_HIDDEN);
}

} // namespace ui
