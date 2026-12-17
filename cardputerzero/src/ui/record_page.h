/*
 * record_page.h -- the recorder's page: the time, the level, and from what
 * and to where.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

#include "audio_record.h"
#include "lvgl.h"

namespace ui {

class RecordPage {
public:
    explicit RecordPage(lv_obj_t* parent);
    void show(bool on);

    /* Twenty times a second while it is seen. */
    void level(platform::AudioRecord& record);
    /* `playing`: something is, and the input is left alone till it stops. */
    void refresh(const platform::RecordStatus& s, bool playing);

private:
    struct Bar {
        lv_obj_t *groove, *fill, *top;
        float now = 0, held = 0;        /* 0..1, along the bar */
        uint32_t held_at = 0;
    };
    lv_obj_t *page_, *dot_, *time_, *hint_, *input_, *detail_, *file_;
    Bar bars_[2];
    bool shown_ = false, stereo_ = true;
};

} // namespace ui
