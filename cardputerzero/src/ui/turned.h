/*
 * turned.h -- a picture turned about its middle, with smooth edges: between
 * four of its pixels for each, and at its sides by how much of the pixel it
 * covers.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>

namespace ui {

/* `from`, w by h, opaque, its middle at (cx, cy) of `to`, W by H, which is
 * written whole: 0xAARRGGBB, clear where the picture is not. Clockwise. */
void turned(const uint32_t* from, int w, int h, double degrees, uint32_t* to, int W, int H, double cx, double cy);

} // namespace ui
