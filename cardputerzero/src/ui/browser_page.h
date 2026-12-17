/*
 * browser_page.h -- Settings' "Web browser": the player's page for a browser
 * (src/web/remote.h), on or off, at which port, where, and which browsers
 * may; and the question when one asks.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "remote.h"
#include "settings_page.h"

namespace ui {

class BrowserPage : public SettingsPage {
public:
    explicit BrowserPage(web::Remote& remote) : remote_(remote) {}
    std::string summary() const override;
    std::vector<Row> rows() const override;
    std::string title() const override;
    std::string activate(int row) override;
    std::string question() const override;
    void answer(bool yes) override { remote_.answer(yes); }

private:
    enum { AddressRow = PortRow + 1, PrintRow, BrowsersRow };
    void set_port(int port) override { remote_.set(remote_.wanted(), port); }

    web::Remote& remote_;
};

} // namespace ui
