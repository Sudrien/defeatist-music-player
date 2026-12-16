/*
 * bluetooth_page.h -- Settings' Bluetooth: what is paired, what there is to
 * pair with, and the question a car or a speaker asks while it is paired,
 * which is put over whatever page is shown.
 *
 * As radio_page.h, shell.cpp shows its rows and gives it the keys.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

#include "bluetooth.h"
#include "list_view.h"

namespace ui {

class BluetoothPage {
public:
    std::string summary();              /* for Settings' row */
    void open() { level_ = List; }
    bool inside() const { return level_ != Closed; }
    std::vector<Row> rows();
    /* The list changes by itself; the cursor stays on what it was on. */
    std::string device_at(int row) const;
    int row_of(const std::string& device, int row) const;
    std::string title() const;
    int activate(int row);              /* the row to be on, or -1: the same */
    int up();                           /* out again: the row to be on */

    /* The question, or "" -- and the keys while there is one. */
    std::string question();
    bool typing() const { return prompt_.kind == platform::BtPrompt::Type; }
    void key(uint32_t k);
    /* What came of the last thing asked, to be shown once; or "". */
    std::string news();

private:
    enum Level { Closed, List, Device };
    enum ListRow { Power, Search, Findable, Devices };

    platform::Bluetooth bt_;
    platform::BtState s_;
    platform::BtPrompt prompt_;
    std::string typed_;
    Level level_ = Closed;
    std::string path_, name_;           /* Device's */
    int row_ = 0;
};

} // namespace ui
