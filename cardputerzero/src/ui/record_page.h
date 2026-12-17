/*
 * record_page.h -- the recorder, as the Tab5 has it: the playing page of a
 * live source, with a red microphone for the cover, REC for LIVE, and the
 * input's levels with nothing ahead of the mark.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <memory>

#include "audio_record.h"
#include "level_bar.h"
#include "lvgl.h"

namespace ui {

class RecordPage {
public:
    explicit RecordPage(lv_obj_t* parent);
    void show(bool on);

    /* Twenty times a second, shown or not: the levels of a recording are. */
    void hear(platform::AudioRecord& record);
    /* `playing`: something is, and the input is left alone till it stops. */
    void refresh(const platform::RecordStatus& s, bool playing);

private:
    lv_obj_t *page_, *mic_, *slash_, *pill_, *gone_, *left_, *title_, *detail_, *file_;
    std::unique_ptr<LevelBar> bar_;
    levelhist_t history_{};
    uint32_t heard_at_ = 0;
    uint32_t red_ms_ = 0;           /* how much of the history is of the recording */
    int levels_x_ = 0;
    bool shown_ = false;
};

} // namespace ui
