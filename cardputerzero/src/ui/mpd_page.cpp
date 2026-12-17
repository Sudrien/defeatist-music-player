/* SPDX-License-Identifier: MIT */
#include "mpd_page.h"

#include <cstdio>

#include "tr.h"

namespace ui {

using State = mpd::Server::State;

static std::string state_name(const mpd::Server& s) {
    switch (s.state()) {
    case State::Starting: case State::On: return _("on");
    case State::NoNetwork:                return _("no network");
    case State::Failed:                   return _("the port is in use");
    default:                              return _("off");
    }
}

std::string MpdPage::summary() const { return server_.state() == State::On ? server_.address() : state_name(server_); }

std::vector<Row> MpdPage::rows() const {
    if (level_ == Typing) return typed_row();
    if (level_ != List) return {};
    std::vector<Row> v;
    v.push_back({same("MPD"), state_name(server_), false});
    v.push_back({_("Port"), std::to_string(server_.wanted_port()), false});
    if (server_.state() == State::On) {
        const mpdside_library_t l = mpdside_library();
        char b[64];
        std::snprintf(b, sizeof b, _("%d tracks"), l.tracks);
        v.push_back({_("Address"), server_.address(), false});
        v.push_back({_("Library"), l.failed && !l.tracks && !l.busy ? std::string(_("This folder cannot be read.")) : l.busy ? std::string(b) + " ..." : std::string(b), false});
        v.push_back({_("Addresses allowed"), std::to_string(mpdside_allowed()), false});
    }
    return v;
}

std::string MpdPage::title() const { return level_ == Typing ? _("A port, then Enter:") : level_ == List ? same("MPD") : ""; }

std::string MpdPage::activate(int row) {
    if (level_ != List) return "";
    if (row == OnRow) {
        server_.set(!server_.wanted(), server_.wanted_port());
    } else if (row == PortRow) {
        type_port();
    } else if (row == LibraryRow) {
        mpdside_reindex();
    } else if (row == AppsRow && mpdside_allowed()) {
        if (!again()) return _("Again, to forget them");
        mpdside_forget();
    }
    return "";
}

std::string MpdPage::question() const {
    char who[64];
    if (!mpdside_asking(who, sizeof who)) return "";
    return std::string(_("Allow this MPD app?")) + "\n\n" + who + "\n\n" + _("Enter: yes    Esc: no");
}

} // namespace ui
