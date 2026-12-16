/* SPDX-License-Identifier: MIT */
#include "bluealsa.h"

#include <algorithm>
#include <systemd/sd-bus.h>

namespace platform {

BlueAlsa bluealsa_outputs(sd_bus* bus, std::vector<std::string>& addresses) {
    addresses.clear();
    sd_bus_creds* owner = nullptr;
    const bool here = sd_bus_get_name_creds(bus, "org.bluealsa", SD_BUS_CREDS_PID, &owner) >= 0;
    sd_bus_creds_unref(owner);
    if (!here) return BlueAlsa::Absent;

    sd_bus_message *ask = nullptr, *m = nullptr;
    int r = sd_bus_message_new_method_call(bus, &ask, "org.bluealsa", "/org/bluealsa", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (r >= 0) r = sd_bus_message_set_auto_start(ask, 0);
    if (r >= 0) r = sd_bus_call(bus, ask, 500000, nullptr, &m);
    sd_bus_message_unref(ask);
    /* /org/bluealsa/hci0/dev_XX_XX_XX_XX_XX_XX/a2dpsrc/sink: its PCM to play
     * music into. The other kinds are the telephone's, or come from there. */
    const std::string kind = "/a2dpsrc/sink";
    if (r >= 0) r = sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}");
    while (r >= 0 && (r = sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}")) > 0) {
        const char* path = nullptr;
        if ((r = sd_bus_message_read(m, "o", &path)) < 0 || (r = sd_bus_message_skip(m, "a{sa{sv}}")) < 0) break;
        const std::string p = path;
        const size_t dev = p.find("/dev_");
        if (dev != std::string::npos && p.size() == dev + 5 + 17 + kind.size() && p.compare(dev + 22, kind.size(), kind) == 0) {
            std::string a = p.substr(dev + 5, 17);
            std::replace(a.begin(), a.end(), '_', ':');
            addresses.push_back(a);
        }
        r = sd_bus_message_exit_container(m);
    }
    sd_bus_message_unref(m);
    return r < 0 ? BlueAlsa::Denied : BlueAlsa::Here;
}

BlueAlsaWatch::~BlueAlsaWatch() { sd_bus_flush_close_unref(bus_); }

std::vector<std::string> BlueAlsaWatch::outputs() {
    std::vector<std::string> a;
    /* What the bus itself says is read, so that it does not pile up. */
    int r = 0;
    while (bus_ && (r = sd_bus_process(bus_, nullptr)) > 0) {}
    if (r < 0) bus_ = sd_bus_close_unref(bus_);
    if (!bus_ && sd_bus_open_system(&bus_) < 0) return a;
    bluealsa_outputs(bus_, a);
    return a;
}

} // namespace platform
