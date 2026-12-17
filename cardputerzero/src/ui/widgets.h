/* widgets.h -- the plain LVGL objects every page is made of.
 * SPDX-License-Identifier: MIT */
#pragma once

#include <string>

#include "fonts.h"
#include "lvgl.h"
#include "rtl.h"

namespace ui {

inline lv_obj_t* box(lv_obj_t* parent, int x, int y, int w, int h, uint32_t colour) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

inline lv_obj_t* label(lv_obj_t* parent, int size, uint32_t colour) {
    lv_obj_t* o = lv_label_create(parent);
    lv_obj_set_style_text_font(o, font(size), 0);
    lv_obj_set_style_text_color(o, lv_color_hex(colour), 0);
    lv_label_set_text(o, "");
    return o;
}

/* For a text that may be somebody's name for something, in any script.
 * Only what changed, unless `again`: it starts a scroll over. */
inline void set_text(lv_obj_t* l, const std::string& t, bool again = false) {
    const std::string s = for_screen(t);
    if (!again && s == lv_label_get_text(l)) return;
    const lv_base_dir_t dir = right_to_left(t) ? LV_BASE_DIR_RTL : LV_BASE_DIR_LTR;
    if (lv_obj_get_style_base_dir(l, LV_PART_MAIN) != dir) lv_obj_set_style_base_dir(l, dir, 0);
    lv_label_set_text(l, s.c_str());
}

inline void visible(lv_obj_t* o, bool on) {
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

} // namespace ui
