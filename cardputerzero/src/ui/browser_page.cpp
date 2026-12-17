/* SPDX-License-Identifier: MIT */
#include "browser_page.h"

#include <cstdio>
#include <cstdlib>

#include "lvgl.h"
#include "tr.h"

namespace ui {

using State = web::Remote::State;

static std::string state_name(const web::Remote& r) {
    switch (r.state()) {
    case State::On:             return _("on");
    case State::PortTaken:      return _("the port is in use");
    case State::PortNotAllowed: return _("the port is not allowed");
    case State::Failed:         return _("cannot be opened");
    default:                    return _("off");
    }
}

std::string BrowserPage::summary() const {
    const std::string at = remote_.state() == State::On ? remote_.address() : "";
    return at.empty() ? state_name(remote_) : at;
}

std::vector<Row> BrowserPage::rows() const {
    if (level_ == Typing) return {{typed_ + "_", "", false}};
    if (level_ != List) return {};
    std::vector<Row> v;
    v.push_back({_("Web browser"), state_name(remote_), false});
    v.push_back({_("Port"), std::to_string(remote_.wanted_port()), false});
    if (remote_.state() == State::On) {
        const std::string at = remote_.address();
        v.push_back({_("Address"), at.empty() ? _("no network") : at, false});
        v.push_back({_("Certificate"), remote_.print(), false});
        v.push_back({_("Browsers allowed"), std::to_string(remote_.allowed()), false});
    }
    return v;
}

std::string BrowserPage::title() const {
    return level_ == Typing ? _("A port, then Enter:") : level_ == List ? _("Web browser") : "";
}

std::string BrowserPage::activate(int row) {
    if (level_ != List) return "";
    if (row == OnRow) {
        remote_.set(!remote_.wanted(), remote_.wanted_port());
    } else if (row == PortRow) {
        typed_.clear();
        level_ = Typing;
    } else if (row == BrowsersRow && remote_.allowed()) {
        if (!forget_at_ || lv_tick_elaps(forget_at_) > 3000) {
            forget_at_ = lv_tick_get() | 1;
            return _("Again, to forget them");
        }
        forget_at_ = 0;
        remote_.forget();
    }
    return "";
}

int BrowserPage::up() {
    const bool typing = level_ == Typing;
    level_ = typing ? List : Closed;
    return typing ? PortRow : 0;
}

std::string BrowserPage::type(uint32_t k) {
    if (k == LV_KEY_BACKSPACE) {
        if (!typed_.empty()) typed_.pop_back();
    } else if (k >= '0' && k <= '9' && typed_.size() < 5) {
        typed_ += static_cast<char>(k);
    } else if (k == LV_KEY_ENTER) {
        const int port = std::atoi(typed_.c_str());
        if (!typed_.empty() && (port < 1 || port > 65535)) return _("A port is 1 to 65535");
        level_ = List;
        if (!typed_.empty()) remote_.set(remote_.wanted(), port);
    }
    return "";
}

std::string BrowserPage::question() const {
    std::string who, code;
    if (!remote_.asking(who, code)) return "";
    return std::string(_("Allow this browser?")) + "\n" + who + "\n\n" + code + "\n\n" + _("Enter: yes    Esc: no");
}

void BrowserPage::key(uint32_t k) {
    if (k == LV_KEY_ENTER || k == LV_KEY_ESC) remote_.answer(k == LV_KEY_ENTER);
}

} // namespace ui
