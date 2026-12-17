/*
 * effects.h -- the Tab5's Fx sheet (fx.c) and turntable (varispeed.c), in
 * the order its player.c runs them. For the output's thread alone, but what
 * is wanted may be set from any.
 *
 * With everything flat nothing is run, and what is heard is the file.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

extern "C" {
#include "fx.h"
#include "varispeed.h"
}

namespace engine {

class Effects {
public:
    /* settings.h's, in its order: each an index into fx.h's tables. */
    enum Which { Bass, Treble, Voice, Echo, Time, LowCut, HighCut, Dust, Width, Wow, Flutter, Count };
    using Sheet = std::array<int, Count>;
    static constexpr Sheet kFlat = {FX_TONE_FLAT, FX_TONE_FLAT, FX_VOX_FLAT, 0, 2, 0, 0, 0, FX_WIDE_FLAT, 0, 0};
    static int steps(int which) { return which == Echo ? FX_ECHO_STEPS : FX_STEPS; }

    Effects();
    void set(int which, int step);
    int get(int which) const { return sheet_[static_cast<size_t>(which)]; }
    /* Indexes into varispeed.h's speeds: played at, and cut at. */
    void set_speed(int played, int cut);
    int played() const { return played_; }
    int cut() const { return cut_; }
    /* Whether any of it is heard; the time alone of an echo is not. */
    bool flat() const { return played_ == cut_ && tone_flat(); }

    /* --- the output's thread's --- */
    uint32_t step() const { return varispeed_step(static_cast<unsigned>(played_), static_cast<unsigned>(cut_)); }
    /* Whether there is any use in run(): also for a while after, as a change
     * is come to gradually. */
    bool wanted(size_t frames, uint32_t rate);
    /* Stereo, at 16 bits' scale. A station turns at 45. */
    void run(float* pcm, size_t frames, uint32_t rate, bool mono, bool live);

private:
    bool tone_flat() const;
    void reset();

    std::array<std::atomic<int>, Count> sheet_;
    std::atomic<int> played_{1}, cut_{1};       /* 33 1/3 */
    uint64_t quiet_ = 0;                        /* frames that have been flat */
    bool running_ = false;
    fx_tone_t tone_{};
    fx_vox_t voice_{};
    fx_echo_t echo_{};
    fx_cut_t low_{}, high_{};
    fx_dust_t dust_{};
    fx_wide_t width_{};
    fx_wow_t wow_{};
    std::vector<float> echo_line_, wow_line_;   /* from when they are first wanted */
};

} // namespace engine
