/*
 * fx_page.h -- 9's page: the speed, and the Tab5's Fx sheet, a row for each
 * (effects.h).
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

#include "effects.h"
#include "list_view.h"

namespace ui {

class FxPage {
public:
    explicit FxPage(engine::Effects& effects) : fx_(effects) {}
    std::vector<Row> rows(bool live) const;
    std::string title() const;          /* with how fast it makes it */
    void change(int row, int by, bool live);     /* left, right: to the end, and no further */
    void flat(int row);                 /* Enter: as the file has it; the last row, all */

private:
    enum { Played, Cut, First };        /* then effects.h's */
    engine::Effects& fx_;
};

} // namespace ui
