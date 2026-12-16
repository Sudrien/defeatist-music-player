/*
 * list_view.h -- rows of text with one chosen, each page's content: a
 * name on the left, a word or a mark on the right. Only the rows that
 * show are LVGL objects, so a folder of a thousand costs what five do.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

#include "lvgl.h"

namespace ui {

struct Row {
    std::string text;
    std::string value;
    bool lit = false;       /* playing, or in force */
    bool name = false;      /* a file's or an episode's, shown without what all
                             * of them start with: a line at the top says what */
};

class ListView {
public:
    ListView(lv_obj_t* parent, int height);
    void set_rows(std::vector<Row> rows);
    const std::vector<Row>& rows() const { return rows_; }
    void set_empty(std::string text) { empty_ = std::move(text); }     /* what no rows say */
    int selected() const { return selected_; }
    void select(int i);
    /* How many rows show: one fewer under that line. */
    int page() const { return static_cast<int>(lines_.size()) - (shared_ ? 1 : 0); }
    void move(int by) { select(selected_ + by); }

private:
    void draw();
    struct Line { lv_obj_t *box, *text, *value; };
    std::vector<Row> rows_;
    std::vector<Line> lines_;
    lv_obj_t *note_, *start_;
    size_t shared_ = 0;     /* bytes left out of each name */
    std::string empty_, said_;
    int selected_ = 0, top_ = 0;
};

} // namespace ui
