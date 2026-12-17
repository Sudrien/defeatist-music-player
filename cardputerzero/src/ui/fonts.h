/* SPDX-License-Identifier: MIT */
#pragma once
#include "lvgl.h"

namespace ui {

/* The board's Noto Sans CJK at `size`, which has the letters of most names a
 * card is likely to hold; behind it LVGL's own font for the symbols and for
 * a PC without Noto; and behind that DejaVu Sans, for Arabic, Persian and
 * Hebrew. Kept until the end. */
const lv_font_t* font(int size);

} // namespace ui
