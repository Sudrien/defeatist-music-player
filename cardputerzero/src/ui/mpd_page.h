/*
 * mpd_page.h -- Settings' "MPD": the server that MPD's apps connect to
 * (src/mpd), on or off, at which port, where, what its library has, and which
 * addresses may; and the question when one asks.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "player.h"
#include "settings_page.h"

namespace ui {

class MpdPage : public SettingsPage {
public:
    explicit MpdPage(mpd::Server& server) : server_(server) {}
    std::string summary() const override;
    std::vector<Row> rows() const override;
    std::string title() const override;
    std::string activate(int row) override;
    std::string question() const override;
    void answer(bool yes) override { mpdside_answer(yes); }

private:
    enum { AddressRow = PortRow + 1, LibraryRow, AppsRow };
    void set_port(int port) override { server_.set(server_.wanted(), port); }

    mpd::Server& server_;
};

} // namespace ui
