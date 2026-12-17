/* rtl.h -- Persian, Arabic, Urdu and Hebrew, as LVGL has to be given them.
 * SPDX-License-Identifier: MIT */
#pragma once

#include <string>

namespace ui {

/* True if the first letter of `t` that has a direction goes right to left. */
bool right_to_left(const std::string& t);

/* `t` with its Arabic letters as Unicode's joined forms, which is what a font
 * has glyphs for, and its vowel signs and invisible marks left out. Still in
 * the order it is read: LVGL turns it round. LVGL would turn an Arabic or
 * Persian number round too, so those are given to it backwards, and loses its
 * way at brackets, so marks that are not drawn are put in. A text with
 * none of these scripts is returned as it is.
 *
 * In place of LVGL's LV_USE_ARABIC_PERSIAN_CHARS, which draws a Persian 2 as
 * 0, and changes the text a label says it has. */
std::string for_screen(const std::string& t);

} // namespace ui
