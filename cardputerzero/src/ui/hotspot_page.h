/*
 * hotspot_page.h -- Settings' "Hotspot": the player as its own Wi-Fi network
 * (platform/hotspot.h), on or off, its name and password, and its address
 * while it is up.
 *
 * The name is the Tab5's, "Defeatist-XXXX" from the Wi-Fi's own address
 * (portalweb_ap_name()). The password is made here once, eight letters and
 * digits that cannot be taken for one another, and kept; Enter twice on it
 * makes another.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "hotspot.h"
#include "settings_page.h"

namespace ui {

class HotspotPage : public SettingsPage {
public:
    explicit HotspotPage(platform::Hotspot& hotspot) : hotspot_(hotspot) {}
    /* As it was left. An empty password is made. */
    void load(bool on, const std::string& password);
    bool on() const { return wanted_; }
    const std::string& password() const { return password_; }
    /* Called each pass: the name once the Wi-Fi's address is known. */
    void look();

    std::string summary() const override;
    std::vector<Row> rows() const override;
    std::string title() const override;
    std::string activate(int row) override;
    std::string question() const override { return ""; }
    void answer(bool) override {}

    static std::string made_password();

private:
    enum { NameRow = PortRow, PasswordRow, AddressRow };
    void set_port(int) override {}
    void ask(bool on);

    platform::Hotspot& hotspot_;
    std::string name_, password_;
    bool wanted_ = false;       /* before the name is known */
};

} // namespace ui
