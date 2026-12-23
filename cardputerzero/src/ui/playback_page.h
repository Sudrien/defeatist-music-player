/*
 * playback_page.h -- what is playing, as the Tab5 shows it on its side:
 * the cover on the left; on the right its bar, the times and the title.
 *
 * The bar is the Tab5's (waveform.c, and draw_level_strip() in ui.c), in
 * its colours: for a file the upper half of its wave, red up to where it
 * is and grey from there; a grey block until that is known. For a station
 * LIVE, and its levels: 40 s behind the mark, and what has come ahead.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "level_bar.h"
#include "lvgl.h"
#include "player_engine.h"
#include "style.h"
#include "track_info.h"

namespace ui {

class PlaybackPage {
public:
    explicit PlaybackPage(lv_obj_t* parent);
    void show(bool on);
    bool shown() const { return shown_; }

    /* Twenty times a second, shown or not: a station's history is. */
    void hear(engine::PlayerEngine& engine);

    const std::string& path() const { return path_; }
    const app::TrackInfo& info() const { return info_; }
    bool has_wave() const { return !wave_.empty(); }
    /* The cover goes round while it plays, as a record does. */
    void set_spinning(bool on) { spinning_ = on; }
    bool spinning() const { return spinning_; }
    void set_wave(const std::vector<uint8_t>& levels);
    void forget_wave() { wave_.clear(); }

    /* What the engine does not say. */
    struct Around {
        bool muted = false;
        bool measuring = false;     /* what plays */
        std::string sleep;          /* what is left, or "" */
        std::string last;           /* a path or a station's name */
    };
    void refresh(const engine::PlayerStatus& s, const Around& a);

private:
    void draw_file(const engine::PlayerStatus& s);
    void draw_station(const engine::PlayerEngine& engine);
    void spin(const engine::PlayerStatus& s, uint32_t ms, double speed);

    lv_obj_t *page_, *art_, *kind_, *listening_, *live_, *status_, *gone_, *left_, *state_, *title_, *artist_, *album_;
    std::unique_ptr<LevelBar> bar_;
    app::TrackInfoReader reader_;
    app::TrackInfo info_;
    lv_image_dsc_t art_image_{};
    static constexpr int kSpunW = 148, kSpunH = kContentHeight;     /* as far as a corner comes; cut off above and below */
    lv_obj_t *frame_, *spun_;
    lv_image_dsc_t spun_image_{};
    std::vector<uint32_t> spun_px_;
    bool spinning_ = true, spun_new_ = true;
    double angle_ = 0, turning_ = 0;        /* degrees; and of its full speed, 0 to 1 */
    std::vector<uint8_t> wave_;             /* heights, a column each; or none */
    std::string path_;                      /* whose it is */
    levelhist_t history_{};
    uint32_t heard_at_ = 0;
    int levels_x_ = 0;                      /* right of LIVE */
    bool shown_ = false;
};

} // namespace ui
