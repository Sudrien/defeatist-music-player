/*
 * hotspot.h -- the player as its own Wi-Fi network, for a phone to open the
 * browser page or an MPD app on where there is no other: NetworkManager's,
 * over the system's D-Bus. The Tab5's hotspot.h, on a system that has the
 * radio.
 *
 * NetworkManager is asked for a profile that is never written down and an
 * activation that lasts while this program's connection to the bus does
 * (AddAndActivateConnection2's "persist": "volatile" and
 * "bind-activation": "dbus-client"). So however this program ends -- Esc,
 * a crash, a kill, the battery -- the hotspot ends with it, NetworkManager
 * forgets it, and goes back to the network it had by itself. Nothing here
 * has to put Wi-Fi back, and nothing is left for the next boot.
 *
 * WPA2, with a password shown on the screen, where the Tab5's is open with
 * the player asking about each phone: NetworkManager's access point has no
 * say over who joins it. The browser page's and MPD's own asking still
 * stand behind it.
 *
 * Most Wi-Fi chips cannot be on a network and be one at once, so the
 * network the player was on is left while the hotspot is up: radio and
 * podcasts have no internet then; files play.
 *
 * One thread has the connection, as bluetooth.h's.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <memory>
#include <string>

namespace platform {

struct HotspotState {
    enum Kind {
        NoManager,      /* no NetworkManager on the bus */
        NoWifi,         /* it has no Wi-Fi device */
        CannotHost,     /* that device cannot be an access point */
        Off, Starting, On,
        Failed,         /* `error` says what NetworkManager said */
    } kind = NoManager;
    std::string mac;            /* the Wi-Fi device's, "AA:BB:..."; "" none */
    std::string address;        /* the player's on its own network, while On */
    std::string error;
};

class Hotspot {
public:
    Hotspot();
    ~Hotspot();         /* down, if it was up */
    Hotspot(const Hotspot&) = delete;
    Hotspot& operator=(const Hotspot&) = delete;

    /* Up as `name`, with `password` (8 to 63 characters), or down. Another
     * name or password while up starts it again. A start that fails is
     * tried again 10 s later while it is still wanted. */
    void set(bool on, const std::string& name, const std::string& password);
    bool wanted() const;
    HotspotState state() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace platform
