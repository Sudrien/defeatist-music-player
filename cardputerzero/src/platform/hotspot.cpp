/* SPDX-License-Identifier: MIT */
#include "hotspot.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <pwd.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <utility>
#include <unistd.h>
#include <vector>

#include "esp_log.h"

namespace platform {
namespace {

const char* TAG = "hotspot";
constexpr const char* kNM = "org.freedesktop.NetworkManager";
constexpr const char* kNMPath = "/org/freedesktop/NetworkManager";
constexpr const char* kProps = "org.freedesktop.DBus.Properties";
constexpr uint32_t kDeviceWifi = 2;             /* NM_DEVICE_TYPE_WIFI */
constexpr uint32_t kCapAp = 0x40;               /* NM_WIFI_DEVICE_CAP_AP */
constexpr uint32_t kActivating = 1, kActivated = 2, kDeactivating = 3, kDeactivated = 4;   /* NMActiveConnectionState */
constexpr auto kLook = std::chrono::seconds(1);
constexpr auto kRetry = std::chrono::seconds(10);  /* hotspot.c RETRY_US */

using Clock = std::chrono::steady_clock;

struct Bus {
    sd_bus* bus = nullptr;
    ~Bus() { if (bus) sd_bus_flush_close_unref(bus); }
};

/* A property that is a u, an s, an o. */
bool get_u(sd_bus* b, const char* path, const char* iface, const char* name, uint32_t* out) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    const int r = sd_bus_get_property_trivial(b, kNM, path, iface, name, &e, 'u', out);
    sd_bus_error_free(&e);
    return r >= 0;
}
bool get_s(sd_bus* b, const char* path, const char* iface, const char* name, std::string* out) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    char* v = nullptr;
    const int r = sd_bus_get_property_string(b, kNM, path, iface, name, &e, &v);
    sd_bus_error_free(&e);
    if (r >= 0 && v) out->assign(v);
    free(v);
    return r >= 0;
}
bool get_o(sd_bus* b, const char* path, const char* iface, const char* name, std::string* out) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message* m = nullptr;
    int r = sd_bus_get_property(b, kNM, path, iface, name, &e, &m, "o");
    sd_bus_error_free(&e);
    const char* v = nullptr;
    if (r >= 0) r = sd_bus_message_read(m, "o", &v);
    if (r >= 0 && v) out->assign(v);
    sd_bus_message_unref(m);
    return r >= 0;
}

/* Of an IP4Config's AddressData, aa{sv}, the first "address". */
std::string first_address(sd_bus* b, const std::string& config) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message* m = nullptr;
    std::string got;
    int r = sd_bus_get_property(b, kNM, config.c_str(), "org.freedesktop.NetworkManager.IP4Config", "AddressData", &e, &m, "aa{sv}");
    sd_bus_error_free(&e);
    if (r >= 0) r = sd_bus_message_enter_container(m, 'a', "a{sv}");
    while (r >= 0 && got.empty() && (r = sd_bus_message_enter_container(m, 'a', "{sv}")) > 0) {
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char* key = nullptr;
            if ((r = sd_bus_message_read(m, "s", &key)) < 0) break;
            const char* v = nullptr;
            if (!std::strcmp(key, "address") && sd_bus_message_read(m, "v", "s", &v) >= 0 && v) got = v;
            else if ((r = sd_bus_message_skip(m, "v")) < 0) break;
            if ((r = sd_bus_message_exit_container(m)) < 0) break;
        }
        if (r >= 0) r = sd_bus_message_exit_container(m);
    }
    sd_bus_message_unref(m);
    return got;
}

} // namespace

struct Hotspot::Impl {
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool quit = false;
    bool want = false;
    bool again = false;                 /* turned on: no waiting to retry */
    std::string name, password;         /* wanted */
    HotspotState state;

    /* The thread's. */
    Bus bus;
    std::string device;                 /* the Wi-Fi device's path */
    std::string active;                 /* the activation, while there is one */
    std::string up_name, up_password;   /* what it was started as */
    Clock::time_point retry_at{};
    std::thread thread;

    Impl() : thread([this] { run(); }) {}
    ~Impl() {
        {
            std::lock_guard<std::mutex> l(mutex);
            quit = true;
        }
        cv.notify_all();
        thread.join();
    }

    void publish(HotspotState::Kind k, const std::string& error = "", const std::string& address = "") {
        std::lock_guard<std::mutex> l(mutex);
        state.kind = k;
        state.error = error;
        state.address = address;
    }

    /* The first Wi-Fi device, and whether it can be an access point. */
    HotspotState::Kind find_device() {
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* m = nullptr;
        int r = sd_bus_call_method(bus.bus, kNM, kNMPath, kNM, "GetDevices", &e, &m, "");
        sd_bus_error_free(&e);
        std::vector<std::string> all;
        if (r >= 0 && sd_bus_message_enter_container(m, 'a', "o") >= 0) {
            for (const char* p = nullptr; sd_bus_message_read(m, "o", &p) > 0;) all.emplace_back(p);
        }
        sd_bus_message_unref(m);
        if (r < 0) return HotspotState::NoManager;
        device.clear();
        for (const std::string& p : all) {
            uint32_t type = 0, caps = 0;
            if (!get_u(bus.bus, p.c_str(), "org.freedesktop.NetworkManager.Device", "DeviceType", &type) || type != kDeviceWifi) continue;
            device = p;
            std::string mac;
            get_s(bus.bus, p.c_str(), "org.freedesktop.NetworkManager.Device.Wireless", "HwAddress", &mac);
            get_u(bus.bus, p.c_str(), "org.freedesktop.NetworkManager.Device.Wireless", "WirelessCapabilities", &caps);
            std::lock_guard<std::mutex> l(mutex);
            state.mac = mac;
            return caps & kCapAp ? HotspotState::Off : HotspotState::CannotHost;
        }
        std::lock_guard<std::mutex> l(mutex);
        state.mac.clear();
        return HotspotState::NoWifi;
    }

    /* AddAndActivateConnection2: the profile, and its options. */
    bool start(const std::string& n, const std::string& pw, std::string* error) {
        sd_bus_message* m = nullptr;
        sd_bus_message* reply = nullptr;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        const passwd* who = getpwuid(getuid());
        const std::string user = std::string("user:") + (who ? who->pw_name : "");
        int r = sd_bus_message_new_method_call(bus.bus, &m, kNM, kNMPath, kNM, "AddAndActivateConnection2");
        const auto ok = [&](int x) { if (r >= 0) r = x; };
        ok(sd_bus_message_open_container(m, 'a', "{sa{sv}}"));
        ok(sd_bus_message_append(m, "{sa{sv}}", "connection", 4,
                                 "id", "s", "Defeatist hotspot",
                                 "type", "s", "802-11-wireless",
                                 "autoconnect", "b", 0,
                                 /* Visible to this user alone, which also
                                  * asks polkit for less (settings.modify.own). */
                                 "permissions", "as", 1, user.c_str()));
        ok(sd_bus_message_open_container(m, 'e', "sa{sv}"));
        ok(sd_bus_message_append(m, "s", "802-11-wireless"));
        ok(sd_bus_message_open_container(m, 'a', "{sv}"));
        ok(sd_bus_message_open_container(m, 'e', "sv"));
        ok(sd_bus_message_append(m, "s", "ssid"));
        ok(sd_bus_message_open_container(m, 'v', "ay"));
        ok(sd_bus_message_append_array(m, 'y', n.data(), n.size()));
        ok(sd_bus_message_close_container(m));
        ok(sd_bus_message_close_container(m));
        ok(sd_bus_message_append(m, "{sv}{sv}", "mode", "s", "ap", "band", "s", "bg"));
        ok(sd_bus_message_close_container(m));
        ok(sd_bus_message_close_container(m));
        ok(sd_bus_message_append(m, "{sa{sv}}", "802-11-wireless-security", 5,
                                 "key-mgmt", "s", "wpa-psk",
                                 "psk", "s", pw.c_str(),
                                 "proto", "as", 1, "rsn",
                                 "pairwise", "as", 1, "ccmp",
                                 "group", "as", 1, "ccmp"));
        /* NetworkManager's own DHCP and DNS for it, at 10.42.0.1. */
        ok(sd_bus_message_append(m, "{sa{sv}}", "ipv4", 1, "method", "s", "shared"));
        ok(sd_bus_message_append(m, "{sa{sv}}", "ipv6", 1, "method", "s", "ignore"));
        ok(sd_bus_message_close_container(m));
        ok(sd_bus_message_append(m, "oo", device.c_str(), "/"));
        ok(sd_bus_message_append(m, "a{sv}", 2, "persist", "s", "volatile", "bind-activation", "s", "dbus-client"));
        if (r >= 0) r = sd_bus_call(bus.bus, m, 30 * 1000 * 1000, &e, &reply);
        const char *conn = nullptr, *act = nullptr;
        if (r >= 0) r = sd_bus_message_read(reply, "oo", &conn, &act);
        if (r >= 0 && act) active = act;
        if (r < 0) *error = e.message ? e.message : std::strerror(-r);
        sd_bus_error_free(&e);
        sd_bus_message_unref(reply);
        sd_bus_message_unref(m);
        return r >= 0;
    }

    void stop() {
        if (active.empty()) return;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_call_method(bus.bus, kNM, kNMPath, kNM, "DeactivateConnection", &e, nullptr, "o", active.c_str());
        sd_bus_error_free(&e);
        ESP_LOGI(TAG, "down");
        active.clear();
    }

    void look() {
        if (!bus.bus) {
            if (sd_bus_open_system(&bus.bus) < 0) {
                bus.bus = nullptr;
                publish(HotspotState::NoManager);
                return;
            }
        }
        for (int r; (r = sd_bus_process(bus.bus, nullptr)) != 0;) {
            if (r < 0) {        /* the bus went: the hotspot with it */
                sd_bus_flush_close_unref(bus.bus);
                bus.bus = nullptr;
                active.clear();
                publish(HotspotState::NoManager);
                return;
            }
        }
        bool w;
        std::string n, pw;
        {
            std::lock_guard<std::mutex> l(mutex);
            w = want;
            if (std::exchange(again, false)) retry_at = {};
            n = name;
            pw = password;
        }
        if (!active.empty() && (!w || n != up_name || pw != up_password)) stop();

        if (!active.empty()) {
            uint32_t s = kDeactivated;
            if (!get_u(bus.bus, active.c_str(), "org.freedesktop.NetworkManager.Connection.Active", "State", &s)) s = kDeactivated;
            if (s == kActivated) {
                std::string config;
                get_o(bus.bus, active.c_str(), "org.freedesktop.NetworkManager.Connection.Active", "Ip4Config", &config);
                publish(HotspotState::On, "", config.size() > 1 ? first_address(bus.bus, config) : "");
                return;
            }
            if (s == kActivating) {
                publish(HotspotState::Starting);
                return;
            }
            if (s == kDeactivating) return;
            /* Ended without being asked: another network was chosen, or the
             * radio was turned off. */
            ESP_LOGW(TAG, "ended by the system");
            active.clear();
            retry_at = Clock::now() + kRetry;
            publish(HotspotState::Failed, "ended by the system");
            return;
        }

        const HotspotState::Kind k = find_device();
        if (k != HotspotState::Off) {
            publish(k);
            return;
        }
        if (!w) {
            publish(HotspotState::Off);
            return;
        }
        if (Clock::now() < retry_at) return;
        std::string error;
        publish(HotspotState::Starting);
        if (start(n, pw, &error)) {
            up_name = n;
            up_password = pw;
            ESP_LOGI(TAG, "up as %s", n.c_str());
        } else {
            ESP_LOGW(TAG, "%s: %s", n.c_str(), error.c_str());
            retry_at = Clock::now() + kRetry;
            publish(HotspotState::Failed, error);
        }
    }

    void run() {
        std::unique_lock<std::mutex> l(mutex);
        while (!quit) {
            l.unlock();
            look();
            l.lock();
            cv.wait_for(l, kLook, [this] { return quit; });
        }
        l.unlock();
        if (bus.bus) stop();
    }
};

Hotspot::Hotspot() : impl_(std::make_unique<Impl>()) {}
Hotspot::~Hotspot() = default;

void Hotspot::set(bool on, const std::string& name, const std::string& password) {
    {
        std::lock_guard<std::mutex> l(impl_->mutex);
        if (on && !impl_->want) impl_->again = true;
        impl_->want = on;
        impl_->name = name;
        impl_->password = password;
    }
    impl_->cv.notify_all();
}

bool Hotspot::wanted() const {
    std::lock_guard<std::mutex> l(impl_->mutex);
    return impl_->want;
}

HotspotState Hotspot::state() const {
    std::lock_guard<std::mutex> l(impl_->mutex);
    return impl_->state;
}

} // namespace platform
