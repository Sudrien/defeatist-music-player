/*
 * playback_page.h -- what is playing, as the Tab5 shows it on its side:
 * the cover on the left; on the right the level strip, the times, the
 * title, and the volume with a meter each for left and right around it.
 *
 * The strip is the track from end to end: its wave, or until that has been
 * measured, as loud as it was heard. For a station it is the last 46 s.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "lvgl.h"
#include "player_engine.h"
#include "track_info.h"

namespace ui {

class PlaybackPage {
public:
    explicit PlaybackPage(lv_obj_t* parent);
    void show(bool on);
    bool shown() const { return shown_; }

    /* Twenty times a second, shown or not: the strip is of all of it. */
    void hear(const engine::PlayerStatus& s, const std::array<int, 2>& peaks);

    /* What there is to say when nothing plays. */
    struct Around {
        int volume = 0;
        bool muted = false;
        std::string sleep;          /* what is left, or "" */
        std::string last;           /* a path or a station's name */
    };
    /* The file's whole wave, when it is known, instead of what was heard. */
    const std::string& path() const { return path_; }
    bool has_wave() const { return !wave_.empty(); }
    void set_wave(const std::vector<uint8_t>& levels);
    void refresh(const engine::PlayerStatus& s, const Around& a);

private:
    static constexpr int kStripW = 184, kStripH = 32;
    void forget(const std::string& path);
    void draw_strip(int now, bool on);
    void draw_meters(int volume, bool muted);

    lv_obj_t *page_, *art_, *kind_, *strip_, *gone_, *left_, *state_, *title_, *artist_, *album_, *speaker_, *track_, *knob_;
    std::array<lv_obj_t*, 2> meters_{};
    app::TrackInfoReader reader_;
    app::TrackInfo info_;
    lv_image_dsc_t art_image_{}, strip_image_{};
    std::array<uint32_t, kStripW * kStripH> strip_px_{};
    std::array<uint8_t, kStripW> heard_{};
    std::vector<uint8_t> wave_;             /* kStripW of it, or none */
    std::string path_;                      /* whose heard_ is */
    int last_ = -1;                         /* the column heard last */
    uint32_t tracks_ = 0;
    uint32_t moved_at_ = 0;                 /* a station's strip */
    std::array<double, 2> meter_db_{-60, -60};
    int volume_ = 0;
    bool muted_ = false, shown_ = false;
};

} // namespace ui
