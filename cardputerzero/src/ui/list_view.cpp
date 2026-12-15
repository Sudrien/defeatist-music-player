/* SPDX-License-Identifier: MIT */
#include "list_view.h"

#include <algorithm>

#include "fonts.h"
#include "style.h"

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
    select(selected_);
}

void ListView::select(int i) {
    const int n = static_cast<int>(rows_.size()), show = static_cast<int>(lines_.size());
    selected_ = std::clamp(i, 0, std::max(0, n - 1));
    top_ = std::clamp(top_, selected_ - show + 1, selected_);
    top_ = std::clamp(top_, 0, std::max(0, n - show));
    draw();
}

void ListView::draw() {
    for (size_t k = 0; k < lines_.size(); k++) {
        const Line& l = lines_[k];
        const size_t i = static_cast<size_t>(top_) + k;
        if (i >= rows_.size()) {
            lv_obj_add_flag(l.box, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const Row& r = rows_[i];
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
            lv_label_set_text(l.text, r.text.c_str());
        }
        if (mode == LV_LABEL_LONG_DOT || r.text != lv_label_get_text(l.text)) lv_label_set_text(l.text, r.text.c_str());
        lv_obj_set_height(l.text, lv_font_get_line_height(font(14)));
    }
    if (rows_.empty()) lv_label_set_text(note_, empty_.c_str());
    if (rows_.empty()) lv_obj_remove_flag(note_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(note_, LV_OBJ_FLAG_HIDDEN);
}

} // namespace ui
