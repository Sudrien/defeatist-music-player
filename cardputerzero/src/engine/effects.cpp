/* SPDX-License-Identifier: MIT */
#include "effects.h"

#include <algorithm>

#include "esp_random.h"

namespace engine {

/* src: chosen. Wow takes 6 s to come to rest (fx.h). */
constexpr uint64_t kAfterSec = 8;

Effects::Effects() {
    for (size_t i = 0; i < Count; i++) sheet_[i] = kFlat[i];
}

void Effects::set(int which, int step) {
    if (which >= 0 && which < Count) sheet_[static_cast<size_t>(which)] = std::clamp(step, 0, steps(which) - 1);
}

void Effects::set_speed(int played, int cut) {
    played_ = std::clamp(played, 0, VARISPEED_RPMS - 1);
    cut_ = std::clamp(cut, 0, VARISPEED_RPMS - 1);
}

bool Effects::tone_flat() const {
    for (size_t i = 0; i < Count; i++) if (i != Time && sheet_[i] != kFlat[i]) return false;
    return true;
}

void Effects::reset() {
    fx_tone_reset(&tone_);
    fx_vox_reset(&voice_);
    fx_cut_reset(&low_);
    fx_cut_reset(&high_);
    fx_dust_reset(&dust_, esp_random() | 1);
    fx_wide_reset(&width_);
    echo_line_.resize(size_t{FX_ECHO_FRAMES} * 2);
    wow_line_.resize(size_t{FX_WOW_FRAMES} * 2);
    fx_echo_init(&echo_, echo_line_.data());
    fx_wow_init(&wow_, reinterpret_cast<float (*)[2]>(wow_line_.data()));
}

bool Effects::wanted(size_t frames, uint32_t rate) {
    if (!tone_flat()) {
        if (!running_) reset();
        running_ = true;
        quiet_ = 0;
    } else if (running_ && (quiet_ += frames) > kAfterSec * rate) {
        running_ = false;
    }
    return running_;
}

/* fx_out_run(), and its reasons for the order. */
void Effects::run(float* pcm, size_t frames, uint32_t rate, bool mono, bool live) {
    const auto at = [this](Which w) { return static_cast<unsigned>(get(w)); };
    fx_vox_runf(&voice_, pcm, frames, mono ? FX_VOX_FLAT : at(Voice), rate);
    fx_dust_runf(&dust_, pcm, frames, at(Dust), rate);
    fx_wow_runf(&wow_, pcm, frames, at(Wow), at(Flutter), varispeed_rpm_thirds[live ? 2 : played()], rate);
    fx_wide_runf(&width_, pcm, frames, mono ? FX_WIDE_FLAT : at(Width), rate);
    fx_tone_runf(&tone_, pcm, frames, at(Bass), at(Treble), rate);
    fx_cut_runf(&low_, true, pcm, frames, at(LowCut), rate);
    fx_cut_runf(&high_, false, pcm, frames, at(HighCut), rate);
    fx_echo_runf(&echo_, pcm, frames, at(Echo), at(Time), rate);
}

} // namespace engine
