/* SPDX-License-Identifier: MIT */
#include "bluetooth_page.h"

#include <algorithm>
#include <cstdio>

#include "lvgl.h"
#include "tr.h"

namespace ui {

using platform::BtDevice;
using platform::BtNote;
using platform::BtPrompt;

std::string BluetoothPage::summary() {
    s_ = bt_.state();
    if (!s_.here) return _("not there");
    if (!s_.powered) return _("off");
    for (const auto& d : s_.devices) if (d.music) return d.name;
    return _("on");
}

std::vector<Row> BluetoothPage::rows() {
    s_ = bt_.state();
    std::vector<Row> v;
    if (level_ == List) {
        v.push_back({_("Bluetooth"), !s_.here ? _("not there") : s_.powered ? _("on") : _("off"), false});
        if (!s_.powered) return v;
        v.push_back({_("search"), s_.searching ? _("searching") : LV_SYMBOL_RIGHT, false});
        v.push_back({_("let others find this"), s_.findable ? s_.alias : LV_SYMBOL_RIGHT, false});
        for (const auto& d : s_.devices) {
            const bool busy = d.path == s_.busy;
            v.push_back({d.name, !d.paired ? busy ? _("pairing") : _("pair")
                                 : busy    ? _("connecting")
                                 : d.music ? _("music") : d.connected ? _("no music") : LV_SYMBOL_RIGHT, d.music});
        }
    } else if (level_ == Device) {
        const auto d = std::find_if(s_.devices.begin(), s_.devices.end(), [&](const BtDevice& x) { return x.path == path_; });
        const bool here = d != s_.devices.end();
        v.push_back({_("music"), path_ == s_.busy ? _("connecting") : here && d->music ? _("on") : _("off"), here && d->music});
        v.push_back({_("forget"), "", false});
    }
    return v;
}

std::string BluetoothPage::device_at(int row) const {
    const size_t i = static_cast<size_t>(row - Devices);
    return level_ == List && row >= Devices && i < s_.devices.size() ? s_.devices[i].path : "";
}

int BluetoothPage::row_of(const std::string& device, int row) const {
    for (size_t i = 0; level_ == List && !device.empty() && i < s_.devices.size(); i++) if (s_.devices[i].path == device) return Devices + static_cast<int>(i);
    return row;
}

std::string BluetoothPage::title() const { return level_ == List ? _("Bluetooth") : level_ == Device ? name_ : ""; }

int BluetoothPage::activate(int row) {
    if (level_ == List) {
        if (row == Power) {
            bt_.power(!s_.powered);
        } else if (row == Search) {
            bt_.search(!s_.searching);
        } else if (row == Findable) {
            bt_.findable(!s_.findable);
        } else if (const size_t i = static_cast<size_t>(row - Devices); row >= Devices && i < s_.devices.size() && s_.busy.empty()) {
            const BtDevice& d = s_.devices[i];
            if (!d.paired) {
                bt_.pair(d.path);
                return -1;
            }
            row_ = row;
            level_ = Device;
            path_ = d.path;
            name_ = d.name;
            return 0;
        }
    } else if (level_ == Device) {
        const auto d = std::find_if(s_.devices.begin(), s_.devices.end(), [&](const BtDevice& x) { return x.path == path_; });
        if (row == 0 && s_.busy.empty()) {
            if (d != s_.devices.end() && d->music) bt_.disconnect(path_);
            else bt_.connect(path_);
        } else if (row == 1) {
            bt_.forget(path_);
            return up();
        }
    }
    return -1;
}

int BluetoothPage::up() {
    if (level_ == Device) {
        level_ = List;
        return row_;
    }
    if (s_.searching) bt_.search(false);
    level_ = Closed;
    return 0;
}

std::string BluetoothPage::question() {
    const BtPrompt p = bt_.state().prompt;
    if (p.id != prompt_.id) typed_.clear();
    prompt_ = p;
    char b[512];
    switch (p.kind) {
    case BtPrompt::Confirm:
        std::snprintf(b, sizeof b, _("Does %s show this number?"), p.name.c_str());
        return std::string(b) + "\n\n" + p.number + "\n\n" + _("Enter: yes    Esc: no");
    case BtPrompt::Allow:
        std::snprintf(b, sizeof b, _("%s wants to be paired."), p.name.c_str());
        return std::string(b) + "\n\n" + _("Enter: yes    Esc: no");
    case BtPrompt::Type:
        std::snprintf(b, sizeof b, _("The PIN that %s shows or was sold with, then Enter:"), p.name.c_str());
        return std::string(b) + "\n\n" + typed_ + "_";
    case BtPrompt::Show:
        std::snprintf(b, sizeof b, _("Enter this number on %s:"), p.name.c_str());
        return std::string(b) + "\n\n" + p.number;
    default:
        return "";
    }
}

void BluetoothPage::key(uint32_t k) {
    const bool type = prompt_.kind == BtPrompt::Type;
    if (k == LV_KEY_ESC) {
        bt_.answer(prompt_.id, false);
    } else if (k == LV_KEY_ENTER) {
        if (!type || !typed_.empty()) bt_.answer(prompt_.id, true, typed_);
    } else if (type && k == LV_KEY_BACKSPACE) {
        if (!typed_.empty()) typed_.pop_back();
    } else if (type && k > ' ' && k < 0x7f && typed_.size() < 16) {
        typed_ += static_cast<char>(k);
    }
}

std::string BluetoothPage::news() {
    std::string why;
    switch (bt_.take_note(why)) {
    case BtNote::Connected:    return _("Connected for music");
    case BtNote::ConnectedElsewhere: return _("Connected, but the bluealsa service keeps the sound. Is this user in the group audio?");
    case BtNote::NoAnswer:     return _("It does not answer. Is it on, and near?");
    case BtNote::Refused:      return _("It refused");
    case BtNote::NoMusicHere:  return _("This system has no music over Bluetooth running");
    case BtNote::NoMusicThere: return _("It does not play music");
    case BtNote::Failed:       return why;
    default:                   return "";
    }
}

} // namespace ui
