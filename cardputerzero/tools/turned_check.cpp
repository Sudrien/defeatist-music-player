/* turned_check.cpp -- turned.cpp: still it is the picture itself, a quarter
 * turn is one, and between them its sides are smooth and its size the same.
 * SPDX-License-Identifier: MIT */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "turned.h"

int main() {
    int fail = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) fail++, std::printf("FAIL %s\n", what); };
    constexpr int W = 148, H = 180;
    for (const auto& [w, h] : {std::pair{120, 120}, {119, 80}, {1, 1}}) {
        std::vector<uint32_t> a(static_cast<size_t>(w * h)), b(static_cast<size_t>(W * H), 7);
        for (int i = 0; i < w * h; i++) a[static_cast<size_t>(i)] = 0xff000000u | static_cast<uint32_t>(i) * 2654435u % 0xffffff;
        const double cx = 62 + (w & 1) / 2.0, cy = 90 + (h & 1) / 2.0;
        const int left = 62 - w / 2, top = 90 - h / 2;
        ui::turned(a.data(), w, h, 0, b.data(), W, H, cx, cy);
        bool same = true;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const bool in = x >= left && x < left + w && y >= top && y < top + h;
            same = same && b[static_cast<size_t>(y * W + x)] == (in ? a[static_cast<size_t>((y - top) * w + x - left)] : 0);
        }
        check(same, "not itself at 0");
    }
    std::vector<uint32_t> a(120 * 120), b(W * H);
    for (size_t i = 0; i < a.size(); i++) a[i] = 0xff000000u | static_cast<uint32_t>(i) * 911u;
    ui::turned(a.data(), 120, 120, 90, b.data(), W, H, 62, 90);
    bool quarter = true;        /* what was at the left is at the top */
    for (int y = 0; y < 120; y++) for (int x = 0; x < 120; x++) quarter = quarter && b[static_cast<size_t>((y + 30) * W + x + 2)] == a[static_cast<size_t>((119 - x) * 120 + y)];
    check(quarter, "not a quarter at 90");

    const std::vector<uint32_t> flat(80 * 80, 0xff4080c0);
    for (int deg = 1; deg < 360; deg += 7) {
        ui::turned(flat.data(), 80, 80, deg, b.data(), W, H, 62, 90);
        double area = 0;
        int part = 0;
        bool colour = true;
        for (const uint32_t p : b) {
            area += (p >> 24) / 255.0;
            part += p >> 24 && p >> 24 < 255;
            colour = colour && (!(p >> 24) || (p & 0xffffff) == 0x4080c0);
        }
        check(std::abs(area - 6400) < 40, "another size");
        check(colour, "another colour");
        check(deg % 90 == 0 || part > 250, "its sides are steps");
    }
    std::puts(fail ? "FAILED" : "all passed");
    return fail != 0;
}
