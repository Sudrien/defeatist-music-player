/* Sizes and colours: the sibling apps' (lothesome-audio-analyzer, night),
 * so that the three look like one hand's.  SPDX-License-Identifier: MIT */
#pragma once
#include <cstdint>

namespace ui {
constexpr int kWidth = 320, kHeight = 170;
constexpr int kTitleHeight = 20, kNavHeight = 26, kNowHeight = 24;
constexpr int kContentHeight = kHeight - kTitleHeight - kNavHeight - kNowHeight;
constexpr uint32_t kBlack = 0x000000, kCard = 0x18181c, kBorder = 0x3d3d3d, kChosen = 0x2b3d38;
constexpr uint32_t kText = 0xe6e6e6, kDim = 0x8a8a8a, kLit = 0x63e2b7, kWarn = 0xf2c97d, kGold = 0xccaa00;
constexpr uint32_t kRed = 0xff3333;     /* the keyboard's, and errant-moving-map's */
} // namespace ui
