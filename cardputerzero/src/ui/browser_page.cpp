/* SPDX-License-Identifier: MIT */
#include "browser_page.h"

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
    if (level_ == Typing) return typed_row();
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
        type_port();
    } else if (row == BrowsersRow && remote_.allowed()) {
        if (!again()) return _("Again, to forget them");
        remote_.forget();
    }
    return "";
}

std::string BrowserPage::question() const {
    std::string who, code;
    if (!remote_.asking(who, code)) return "";
    return std::string(_("Allow this browser?")) + "\n" + who + "\n\n" + code + "\n\n" + _("Enter: yes    Esc: no");
}

} // namespace ui
