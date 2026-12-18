/*
 * settings.h -- what is kept between runs, in
 * $XDG_CONFIG_HOME/defeatist/settings (else ~/.config): a line a value,
 * "volume=60". Lines it does not know are kept as they are.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

namespace app {

struct Settings {
    int volume = 60;
    int order = 1;          /* play_order_t: ALL */
    bool replaygain = true;
    bool spin = true;       /* the cover goes round */
    int crossfade = 0;      /* seconds, 0 off */
    bool crossfade_album = false;   /* within one folder too */
    std::string language;   /* "ja"; empty: as the system */
    std::string folder;     /* where the Files page was */
    std::string track;      /* what was playing */
    std::string station;    /* or the station's URL, and its name */
    std::string station_name;

    bool remote = false;    /* the page for a browser, and its port */
    int remote_port = 8443; /* src: chosen; below 1024 is root's */
    bool mpd = false;       /* the server for MPD's apps */
    int mpd_port = 6600;    /* MPD's */
    bool hotspot = false;   /* the player as its own Wi-Fi network */
    std::string hotspot_password;   /* empty: one is made */

    std::string fx;         /* effects.h's steps, "22202000200"; empty: flat */

    void load();
    /* Written beside and moved over, so that a battery giving out leaves
     * the old one or the new one. False if it could not be. */
    bool save() const;
    static std::string path();
};

} // namespace app
