/* SPDX-License-Identifier: MIT */
#include "arrow.h"

#include <array>
#include <cmath>
#include <cstdint>

#include "style.h"
#include "widgets.h"

namespace ui {
namespace {

/* How much of each pixel the triangle covers, to be coloured: up's, and the
 * others by turning it. */
constexpr int kArrowLong = 11, kArrowShort = 7;
struct Drawn {
    std::array<uint8_t, kArrowLong * kArrowShort> alpha{};
    int w = 0, h = 0;
};
const Drawn& drawn(int which) {
    static const std::array<Drawn, 4> all = [] {
        std::array<Drawn, 4> v;
        for (size_t k = 0; k < 4; k++) {
            Drawn& a = v[k];
            a.w = k < 2 ? kArrowLong : kArrowShort;
            a.h = k < 2 ? kArrowShort : kArrowLong;
            for (int y = 0; y < a.h; y++) {
                for (int x = 0; x < a.w; x++) {
                    int in = 0;
                    for (int s = 0; s < 64; s++) {
                        const double px = x + (s % 8 + 0.5) / 8, py = y + (s / 8 + 0.5) / 8;
                        const double across = k < 2 ? px : py, along = k < 2 ? py : px;
                        const double from_tip = k % 2 ? kArrowShort - along : along;
                        in += std::abs(across - kArrowLong / 2.0) <= from_tip * kArrowLong / 2.0 / kArrowShort;
                    }
                    a.alpha[static_cast<size_t>(y * a.w + x)] = static_cast<uint8_t>(in * 255 / 64);
                }
            }
        }
        return v;
    }();
    return all[static_cast<size_t>(which)];
}

} // namespace

lv_obj_t* arrow(lv_obj_t* parent, Arrow which) {
    static std::array<lv_image_dsc_t, 4> images;
    const Drawn& a = drawn(static_cast<int>(which));
    lv_image_dsc_t& d = images[static_cast<size_t>(which)];
    d = {};
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_A8;
    d.header.w = static_cast<uint16_t>(a.w);
    d.header.h = static_cast<uint16_t>(a.h);
    d.header.stride = static_cast<uint16_t>(a.w);
    d.data_size = static_cast<uint32_t>(a.w * a.h);
    d.data = a.alpha.data();
    lv_obj_t* o = lv_image_create(parent);
    lv_image_set_src(o, &d);
    lv_obj_set_style_image_recolor(o, lv_color_hex(kRed), 0);
    lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
    visible(o, false);
    return o;
}

int arrow_w(Arrow which) { return drawn(static_cast<int>(which)).w; }
int arrow_h(Arrow which) { return drawn(static_cast<int>(which)).h; }

} // namespace ui
