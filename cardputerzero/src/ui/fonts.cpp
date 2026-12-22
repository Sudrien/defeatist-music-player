/* SPDX-License-Identifier: MIT */
#include "fonts.h"

#include <map>
#include <unistd.h>

#include "src/libs/freetype/lv_freetype.h"

namespace ui {

namespace {

const lv_font_t* from_file(const char* path, int size) {
    return access(path, R_OK) == 0
               ? lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                         static_cast<uint32_t>(size), LV_FREETYPE_FONT_STYLE_NORMAL)
               : nullptr;
}

} // namespace

const lv_font_t* font(int size) {
    static std::map<int, const lv_font_t*> made;
    if (const auto it = made.find(size); it != made.end()) return it->second;
    static std::map<int, lv_font_t> owns;
    lv_font_t& own = owns[size];
    own = size <= 12 ? lv_font_montserrat_12 : size <= 14 ? lv_font_montserrat_14
                         : size <= 18 ? lv_font_montserrat_18 : lv_font_montserrat_28;
    /* Last, as it has other pictures at some of the symbols' codes. */
    own.fallback = from_file("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", size);
    auto* f = const_cast<lv_font_t*>(from_file("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", size));
    /* The launcher's own (package applaunch), where there is no Noto. */
    if (!f) f = const_cast<lv_font_t*>(from_file("/usr/share/APPLaunch/share/font/AlibabaPuHuiTi-3-55-Regular.ttf", size));
    if (f) f->fallback = &own;
    return made[size] = f ? f : &own;
}

} // namespace ui
