/*
 * level_bar.h -- the right half of the playing page, which a file, a
 * station and the recorder share: the bar everything is drawn in, and what
 * a live source has in it, a word on a pill and then its levels -- 40 s
 * behind the mark, and ahead of it what has come and not been heard. The
 * Tab5's draw_live(), draw_rec() and draw_level_strip().
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstdint>

#include "levelhist.h"
#include "lvgl.h"

namespace ui {

constexpr int kBarX = 130;              /* right of the cover */
constexpr int kBarW = 184, kBarH = 52, kBarTall = kBarH + 2;
/* ui.c's C_WAVE_PAST, C_WAVE_FUTURE, C_PLAYHEAD and C_TRACK. */
constexpr uint32_t kPast = 0xd13b2c, kFuture = 0x6e6e6e, kHead = 0xffffff, kGroove = 0x3a3a3a;

/* An image over pixels of ours. */
void describe(lv_image_dsc_t& d, int w, int h, const void* px);

class LevelBar {
public:
    explicit LevelBar(lv_obj_t* parent);
    void clear();
    void column(int x, int h, uint32_t colour);         /* up from the line all stands on */
    void mark(int x);                                   /* two wide, the bar's height */
    void gap(int x);                                    /* nothing there, for a chapter's start */
    /* From `left` on. `grey` of the columns behind the mark, the oldest, are
     * in that colour and not red; `ahead` may be none. */
    void levels(const levelhist_t& past, int left, int grey, const uint8_t* ahead, int ahead_ms);
    void done();                                        /* onto the screen */

private:
    lv_obj_t* image_;
    lv_image_dsc_t dsc_{};
    std::array<uint32_t, kBarW * kBarTall> px_{};
};

/* LIVE's, at the bar's left end. Says where the levels begin. */
lv_obj_t* pill(lv_obj_t* parent);
int set_pill(lv_obj_t* p, const char* word, uint32_t colour);

} // namespace ui
