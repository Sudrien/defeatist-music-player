/*
 * browser_page.h -- Settings' "Web browser": the player's page for a browser
 * (src/web/remote.h), on or off, at which port, where, and which browsers
 * may; and the question when one asks.
 *
 * As bluetooth_page.h, shell.cpp shows its rows and gives it the keys.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "list_view.h"
#include "remote.h"

namespace ui {

class BrowserPage {
public:
    explicit BrowserPage(web::Remote& remote) : remote_(remote) {}
    std::string summary() const;            /* for Settings' row */
    void open() { level_ = List; }
    bool inside() const { return level_ != Closed; }
    std::vector<Row> rows() const;
    std::string title() const;
    /* What to say of it, or "". */
    std::string activate(int row);
    int row() const { return level_ == Typing ? 0 : PortRow; }
    int up();                               /* out again: the row to be on */
    bool typing() const { return level_ == Typing; }
    std::string type(uint32_t key);         /* the same */

    /* The question, or "" -- and the keys while there is one. */
    std::string question() const;
    void key(uint32_t k);

private:
    enum Level { Closed, List, Typing };
    enum ListRow { OnRow, PortRow, AddressRow, PrintRow, BrowsersRow };

    web::Remote& remote_;
    Level level_ = Closed;
    std::string typed_;
    uint32_t forget_at_ = 0;                /* asked once, then */
};

} // namespace ui
