/* SPDX-License-Identifier: MIT */
#include "turned.h"

#include <algorithm>
#include <cmath>

namespace ui {

void turned(const uint32_t* from, int w, int h, double degrees, uint32_t* to, int W, int H, double cx, double cy) {
    const float s = static_cast<float>(std::sin(degrees * M_PI / 180)), c = static_cast<float>(std::cos(degrees * M_PI / 180));
    const float w2 = static_cast<float>(w) / 2, h2 = static_cast<float>(h) / 2;
    for (int y = 0; y < H; y++) {
        const float dy = static_cast<float>(y + 0.5 - cy);
        for (int x = 0; x < W; x++) {
            const float dx = static_cast<float>(x + 0.5 - cx);
            const float u = c * dx + s * dy + w2, v = c * dy - s * dx + h2;
            /* How far inside its nearest sides. */
            const float in_u = std::min(u, static_cast<float>(w) - u) + 0.5f, in_v = std::min(v, static_cast<float>(h) - v) + 0.5f;
            uint32_t& out = to[y * W + x];
            out = 0;
            if (in_u <= 0 || in_v <= 0) continue;
            const int a = static_cast<int>(std::min(in_u, 1.0f) * std::min(in_v, 1.0f) * 255 + 0.5f);
            const int px = static_cast<int>(std::clamp(u - 0.5f, 0.0f, static_cast<float>(w - 1)) * 256 + 0.5f);
            const int py = static_cast<int>(std::clamp(v - 0.5f, 0.0f, static_cast<float>(h - 1)) * 256 + 0.5f);
            const int x0 = px >> 8, y0 = py >> 8, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
            const uint32_t fx = static_cast<uint32_t>(px & 255), fy = static_cast<uint32_t>(py & 255);
            const uint32_t p[4] = {from[y0 * w + x0], from[y0 * w + x1], from[y1 * w + x0], from[y1 * w + x1]};
            const uint32_t k[4] = {(256 - fx) * (256 - fy), fx * (256 - fy), (256 - fx) * fy, fx * fy};
            out = static_cast<uint32_t>(a) << 24;
            for (int shift = 0; shift < 24; shift += 8) {
                uint32_t sum = 1 << 15;
                for (int i = 0; i < 4; i++) sum += (p[i] >> shift & 255) * k[i];
                out |= (sum >> 16) << shift;
            }
        }
    }
}

} // namespace ui
