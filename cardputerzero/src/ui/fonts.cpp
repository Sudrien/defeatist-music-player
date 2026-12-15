/* SPDX-License-Identifier: MIT */
#include "fonts.h"

#include <map>
#include <unistd.h>

#include "src/libs/freetype/lv_freetype.h"

namespace ui {

const lv_font_t* font(int size) {
    static std::map<int, const lv_font_t*> made;
    if (const auto it = made.find(size); it != made.end()) return it->second;
    const lv_font_t* own = size <= 12 ? &lv_font_montserrat_12 : size <= 14 ? &lv_font_montserrat_14
                         : size <= 18 ? &lv_font_montserrat_18 : &lv_font_montserrat_28;
    const char* path = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
    lv_font_t* f = access(path, R_OK) == 0
                       ? lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                                 static_cast<uint32_t>(size), LV_FREETYPE_FONT_STYLE_NORMAL)
                       : nullptr;
    if (f) f->fallback = own;
    return made[size] = f ? f : own;
}

} // namespace ui
