/* SPDX-License-Identifier: MIT */
#include "hotspot_page.h"

#include <cstdio>
#include <cstdlib>
#include <sys/random.h>

#include "portalweb.h"
#include "tr.h"

namespace ui {

using platform::HotspotState;

std::string HotspotPage::made_password() {
    static const char kFrom[] = "abcdefghjkmnpqrstuvwxyz23456789";     /* no l 1, o 0, i */
    unsigned char r[8] = {};
    if (getrandom(r, sizeof r, 0) != static_cast<ssize_t>(sizeof r)) {
        for (auto& b : r) b = static_cast<unsigned char>(std::rand());
    }
    std::string p;
    for (unsigned char b : r) p += kFrom[b % (sizeof kFrom - 1)];
    return p;
}

void HotspotPage::load(bool on, const std::string& password) {
    password_ = password.size() >= 8 && password.size() <= 63 ? password : made_password();
    wanted_ = on;
}

void HotspotPage::look() {
    if (!name_.empty()) return;
    const std::string mac = hotspot_.state().mac;
    unsigned b[6];
    if (std::sscanf(mac.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return;
    uint8_t m[6];
    for (int i = 0; i < 6; i++) m[i] = static_cast<uint8_t>(b[i]);
    char n[33];
    portalweb_ap_name(m, n, sizeof n);
    name_ = n;
    if (wanted_) ask(true);
}

void HotspotPage::ask(bool on) {
    wanted_ = on;
    if (!name_.empty() || !on) hotspot_.set(on, name_, password_);
}

static std::string state_name(const HotspotState& s, bool wanted) {
    switch (s.kind) {
    case HotspotState::NoManager:  return _("no NetworkManager");
    case HotspotState::NoWifi:     return _("no Wi-Fi");
    case HotspotState::CannotHost: return _("this Wi-Fi cannot");
    case HotspotState::Starting:   return _("starting");
    case HotspotState::On:         return _("on");
    case HotspotState::Failed:     return _("not started");
    default:                       return wanted ? _("starting") : _("off");
    }
}

std::string HotspotPage::summary() const {
    const HotspotState s = hotspot_.state();
    return s.kind == HotspotState::On ? name_ : state_name(s, wanted_);
}

std::vector<Row> HotspotPage::rows() const {
    if (level_ != List) return {};
    const HotspotState s = hotspot_.state();
    std::vector<Row> v;
    v.push_back({_("Hotspot"), state_name(s, wanted_), false});
    v.push_back({_("Name"), name_.empty() ? "-" : name_, false});
    v.push_back({_("Password"), password_, false});
    if (s.kind == HotspotState::On && !s.address.empty()) v.push_back({_("Address"), s.address, false});
    if (s.kind == HotspotState::Failed && !s.error.empty()) v.push_back({s.error, "", false});
    return v;
}

std::string HotspotPage::title() const { return level_ == List ? _("Hotspot") : ""; }

std::string HotspotPage::activate(int row) {
    if (level_ != List) return "";
    const HotspotState s = hotspot_.state();
    if (row == OnRow) {
        if (s.kind == HotspotState::NoManager || s.kind == HotspotState::NoWifi || s.kind == HotspotState::CannotHost) return state_name(s, false);
        ask(!wanted_);
        if (wanted_) return _("The Wi-Fi network is left while it is on.");
    } else if (row == PasswordRow) {
        if (!again()) return _("Again, for a new password");
        password_ = made_password();
        if (wanted_) ask(true);
    }
    return "";
}

} // namespace ui
