/* SPDX-License-Identifier: MIT */
#pragma once
#include "lvgl.h"

namespace ui {

/* The board's Noto Sans CJK at `size`, which has the letters of every
 * name a card is likely to hold, and behind it LVGL's own font for the
 * symbols and for a PC without Noto. Kept until the end. */
const lv_font_t* font(int size);

} // namespace ui
