/* SPDX-License-Identifier: MIT */
#include "settings_page.h"

#include <cstdlib>

#include "lvgl.h"
#include "tr.h"

namespace ui {

int SettingsPage::up() {
    const bool typing = level_ == Typing;
    level_ = typing ? List : Closed;
    return typing ? PortRow : 0;
}

void SettingsPage::type_port() {
    typed_.clear();
    level_ = Typing;
}

bool SettingsPage::again() {
    const bool is = asked_at_ && lv_tick_elaps(asked_at_) <= 3000;
    asked_at_ = is ? 0 : lv_tick_get() | 1;
    return is;
}

std::string SettingsPage::type(uint32_t k) {
    if (k == LV_KEY_BACKSPACE) {
        if (!typed_.empty()) typed_.pop_back();
    } else if (k >= '0' && k <= '9' && typed_.size() < 5) {
        typed_ += static_cast<char>(k);
    } else if (k == LV_KEY_ENTER) {
        const int port = std::atoi(typed_.c_str());
        if (!typed_.empty() && (port < 1 || port > 65535)) return _("A port is 1 to 65535");
        level_ = List;
        if (!typed_.empty()) set_port(port);
    }
    return "";
}

} // namespace ui
