/*
 * settings_page.h -- a page of Settings' own for something that answers the
 * network: shell.cpp shows its rows, gives it the keys, and puts its question
 * over whatever page is shown.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "list_view.h"

namespace ui {

class SettingsPage {
public:
    virtual ~SettingsPage() = default;
    virtual std::string summary() const = 0;        /* for Settings' row */
    virtual std::vector<Row> rows() const = 0;
    virtual std::string title() const = 0;
    /* Enter on a row: what to say of it, or "". */
    virtual std::string activate(int row) = 0;
    /* The question, or "" -- and the answer. */
    virtual std::string question() const = 0;
    virtual void answer(bool yes) = 0;

    void open() { level_ = List; }
    bool inside() const { return level_ != Closed; }
    int row() const { return level_ == Typing ? 0 : PortRow; }
    int up();                               /* out again: the row to be on */
    bool typing() const { return level_ == Typing; }
    std::string type(uint32_t key);         /* as activate() */

protected:
    enum Level { Closed, List, Typing };
    enum { OnRow, PortRow };                /* each has these first */

    virtual void set_port(int port) = 0;
    void type_port();
    /* Whether this is the second time of asking. */
    bool again();
    std::vector<Row> typed_row() const { return {{typed_ + "_", "", false}}; }

    Level level_ = Closed;

private:
    std::string typed_;
    uint32_t asked_at_ = 0;
};

} // namespace ui
