/*
 * hotspot_check.cpp -- the hotspot, against a NetworkManager of this
 * program's own on a bus of its own: what it is asked for, up, another
 * password, ended by the system, refused, down, and down at the end.
 *
 *     hotspot_check <dbus-daemon>
 *     hotspot_check --serve       on $DBUS_SYSTEM_BUS_ADDRESS, for
 *                                 screenshots.sh: up as soon as asked
 *
 * SPDX-License-Identifier: MIT
 */
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>

#include "esp_log.h"
#include "hotspot.h"

using platform::Hotspot;
using platform::HotspotState;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static bool until(const std::function<bool()>& f, int ms = 5000) {
    for (int i = 0; i < ms / 10; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

/* ------------------------------------------------------------------ */
/* NetworkManager                                                      */
/* ------------------------------------------------------------------ */

struct Mock {
    sd_bus* bus = nullptr;
    std::atomic<bool> quit{false};
    std::mutex mutex;
    /* Said by the test. */
    uint32_t caps = 0x40 | 0x10;
    uint32_t state = 1;                 /* of the activation */
    bool refuse = false;
    bool up_at_once = false;
    /* Asked of it. */
    int added = 0, deactivated = 0;
    std::string device, deactivated_path;
    std::map<std::string, std::string> got;     /* "802-11-wireless.ssid" and the like; options as "options.persist" */

    static Mock& me() { static Mock m; return m; }

    static int get_devices(sd_bus_message* m, void*, sd_bus_error*) {
        return sd_bus_reply_method_return(m, "ao", 2, "/org/freedesktop/NetworkManager/Devices/1", "/org/freedesktop/NetworkManager/Devices/2");
    }

    /* a{sv} into got, under `prefix.` */
    static int read_dict(sd_bus_message* m, const std::string& prefix, std::map<std::string, std::string>& out) {
        int r = sd_bus_message_enter_container(m, 'a', "{sv}");
        if (r < 0) return r;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *k = nullptr, *type = nullptr;
            char kind = 0;
            if ((r = sd_bus_message_read(m, "s", &k)) < 0 || (r = sd_bus_message_peek_type(m, &kind, &type)) < 0) return r;
            const std::string t = type ? type : "", key = prefix + "." + k;
            if (t == "s") {
                const char* v = nullptr;
                if ((r = sd_bus_message_read(m, "v", "s", &v)) < 0) return r;
                out[key] = v;
            } else if (t == "b") {
                int v = 0;
                if ((r = sd_bus_message_read(m, "v", "b", &v)) < 0) return r;
                out[key] = v ? "true" : "false";
            } else if (t == "ay") {
                const void* p = nullptr;
                size_t n = 0;
                if ((r = sd_bus_message_enter_container(m, 'v', "ay")) < 0 || (r = sd_bus_message_read_array(m, 'y', &p, &n)) < 0 ||
                    (r = sd_bus_message_exit_container(m)) < 0) return r;
                out[key] = std::string(static_cast<const char*>(p), n);
            } else if (t == "as") {
                std::string all;
                if ((r = sd_bus_message_enter_container(m, 'v', "as")) < 0 || (r = sd_bus_message_enter_container(m, 'a', "s")) < 0) return r;
                for (const char* v = nullptr; (r = sd_bus_message_read(m, "s", &v)) > 0;) all += std::string(all.empty() ? "" : ",") + v;
                if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
                out[key] = all;
            } else if ((r = sd_bus_message_skip(m, "v")) < 0) {
                return r;
            }
            if ((r = sd_bus_message_exit_container(m)) < 0) return r;
        }
        return r < 0 ? r : sd_bus_message_exit_container(m);
    }

    static int add(sd_bus_message* m, void*, sd_bus_error* e) {
        Mock& k = me();
        std::map<std::string, std::string> got;
        int r = sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
        while (r >= 0 && (r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
            const char* setting = nullptr;
            if ((r = sd_bus_message_read(m, "s", &setting)) < 0 || (r = read_dict(m, setting, got)) < 0) break;
            r = sd_bus_message_exit_container(m);
        }
        if (r >= 0) r = sd_bus_message_exit_container(m);
        const char *dev = nullptr, *spec = nullptr;
        if (r >= 0) r = sd_bus_message_read(m, "oo", &dev, &spec);
        if (r >= 0) r = read_dict(m, "options", got);
        if (r < 0) return r;
        std::lock_guard<std::mutex> l(k.mutex);
        k.added++;
        k.got = got;
        k.device = dev;
        if (k.refuse) return sd_bus_error_set(e, "org.freedesktop.NetworkManager.PermissionDenied", "Not authorized to control networking.");
        k.state = k.up_at_once ? 2 : 1;
        return sd_bus_reply_method_return(m, "ooa{sv}", "/org/freedesktop/NetworkManager/Settings/9",
                                          "/org/freedesktop/NetworkManager/ActiveConnection/9", 0);
    }

    static int deactivate(sd_bus_message* m, void*, sd_bus_error*) {
        Mock& k = me();
        const char* p = nullptr;
        if (const int r = sd_bus_message_read(m, "o", &p); r < 0) return r;
        std::lock_guard<std::mutex> l(k.mutex);
        k.deactivated++;
        k.deactivated_path = p;
        k.state = 4;
        return sd_bus_reply_method_return(m, "");
    }

    static int u_prop(sd_bus*, const char* path, const char* iface, const char* prop, sd_bus_message* reply, void*, sd_bus_error*) {
        Mock& k = me();
        std::lock_guard<std::mutex> l(k.mutex);
        const std::string p = path, i = iface, n = prop;
        uint32_t v = 0;
        if (n == "DeviceType") v = p.back() == '1' ? 2 : 1;
        else if (n == "WirelessCapabilities") v = k.caps;
        else if (n == "State") v = k.state;
        (void)i;
        return sd_bus_message_append(reply, "u", v);
    }

    static int s_prop(sd_bus*, const char*, const char*, const char* prop, sd_bus_message* reply, void*, sd_bus_error*) {
        if (!std::strcmp(prop, "HwAddress")) return sd_bus_message_append(reply, "s", "02:00:00:00:00:01");
        return sd_bus_message_append(reply, "o", "/org/freedesktop/NetworkManager/IP4Config/9");     /* Ip4Config */
    }

    static int addresses(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*, sd_bus_error*) {
        return sd_bus_message_append(reply, "aa{sv}", 1, 2, "address", "s", "10.42.0.1", "prefix", "u", 24);
    }

    bool start(const char* address) {
        static const sd_bus_vtable manager[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_METHOD("GetDevices", "", "ao", get_devices, 0),
            SD_BUS_METHOD("AddAndActivateConnection2", "a{sa{sv}}ooa{sv}", "ooa{sv}", add, 0),
            SD_BUS_METHOD("DeactivateConnection", "o", "", deactivate, 0),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable device[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("DeviceType", "u", u_prop, 0, 0),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable wireless[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("HwAddress", "s", s_prop, 0, 0),
            SD_BUS_PROPERTY("WirelessCapabilities", "u", u_prop, 0, 0),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable active[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("State", "u", u_prop, 0, 0),
            SD_BUS_PROPERTY("Ip4Config", "o", s_prop, 0, 0),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable ip4[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("AddressData", "aa{sv}", addresses, 0, 0),
            SD_BUS_VTABLE_END,
        };
        const char* nm = "org.freedesktop.NetworkManager";
        return sd_bus_new(&bus) >= 0 && sd_bus_set_address(bus, address) >= 0 && sd_bus_set_bus_client(bus, 1) >= 0 && sd_bus_start(bus) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager", nm, manager, nullptr) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager/Devices/1", "org.freedesktop.NetworkManager.Device", device, nullptr) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager/Devices/2", "org.freedesktop.NetworkManager.Device", device, nullptr) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager/Devices/1", "org.freedesktop.NetworkManager.Device.Wireless", wireless, nullptr) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager/ActiveConnection/9", "org.freedesktop.NetworkManager.Connection.Active", active, nullptr) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/NetworkManager/IP4Config/9", "org.freedesktop.NetworkManager.IP4Config", ip4, nullptr) >= 0 &&
               sd_bus_request_name(bus, nm, 0) >= 0;
    }

    void run() {
        while (!quit) {
            if (sd_bus_process(bus, nullptr) > 0) continue;
            sd_bus_wait(bus, 20000);
        }
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
    }

    template <class F> auto with(F f) {
        std::lock_guard<std::mutex> l(mutex);
        return f();
    }
};

/* ------------------------------------------------------------------ */

static void checks(const std::string& address) {
    Mock& mock = Mock::me();
    CHECK(mock.start(address.c_str()), "no NetworkManager of our own");
    std::thread t([&] { mock.run(); });
    {
        auto h = std::make_unique<Hotspot>();
        CHECK(until([&] { return h->state().kind == HotspotState::Off; }), "not Off: %d", h->state().kind);
        CHECK(h->state().mac == "02:00:00:00:00:01", "mac %s", h->state().mac.c_str());

        /* What is asked for. */
        h->set(true, "Defeatist-ABCD", "pass word1");
        CHECK(until([&] { return mock.with([&] { return mock.added == 1; }); }), "not asked for");
        mock.with([&] {
            const auto& g = mock.got;
            const auto is = [&](const char* k, const char* v) {
                const auto f = g.find(k);
                CHECK(f != g.end() && f->second == v, "%s is %s, not %s", k, f == g.end() ? "missing" : f->second.c_str(), v);
            };
            is("802-11-wireless.ssid", "Defeatist-ABCD");
            is("802-11-wireless.mode", "ap");
            is("802-11-wireless-security.key-mgmt", "wpa-psk");
            is("802-11-wireless-security.psk", "pass word1");
            is("802-11-wireless-security.proto", "rsn");
            is("ipv4.method", "shared");
            is("connection.type", "802-11-wireless");
            is("connection.autoconnect", "false");
            is("options.persist", "volatile");
            is("options.bind-activation", "dbus-client");
            CHECK(g.count("connection.permissions") && g.at("connection.permissions").rfind("user:", 0) == 0, "not this user's");
            CHECK(mock.device == "/org/freedesktop/NetworkManager/Devices/1", "on %s", mock.device.c_str());
            return 0;
        });
        CHECK(until([&] { return h->state().kind == HotspotState::Starting; }), "not Starting");
        mock.with([&] { return mock.state = 2; });
        CHECK(until([&] { return h->state().kind == HotspotState::On; }), "not On");
        CHECK(h->state().address == "10.42.0.1", "at %s", h->state().address.c_str());

        /* Another password: down and up again. */
        h->set(true, "Defeatist-ABCD", "pass word2");
        CHECK(until([&] { return mock.with([&] { return mock.added == 2; }); }), "not started again");
        mock.with([&] {
            CHECK(mock.deactivated == 1 && mock.deactivated_path == "/org/freedesktop/NetworkManager/ActiveConnection/9", "not ended first");
            CHECK(mock.got["802-11-wireless-security.psk"] == "pass word2", "the old password");
            return 0;
        });

        /* Ended by the system, as by another network chosen. */
        mock.with([&] { return mock.state = 4; });
        CHECK(until([&] { return h->state().kind == HotspotState::Failed; }), "not seen to end");
        CHECK(mock.with([&] { return mock.added; }) == 2, "tried again at once");

        /* Off; and on again comes at once, not in 10 s. */
        h->set(false, "Defeatist-ABCD", "pass word2");
        CHECK(until([&] { return h->state().kind == HotspotState::Off; }), "not Off");
        h->set(true, "Defeatist-ABCD", "pass word2");
        CHECK(until([&] { return mock.with([&] { return mock.added == 3; }); }, 3000), "not on again at once");
        mock.with([&] { return mock.state = 2; });
        CHECK(until([&] { return h->state().kind == HotspotState::On; }), "not On again");
        h->set(false, "", "");
        CHECK(until([&] { return mock.with([&] { return mock.deactivated == 2; }); }), "not ended when turned off");

        /* Up, and the program ends. */
        h->set(true, "Defeatist-ABCD", "pass word2");
        CHECK(until([&] { return mock.with([&] { return mock.added == 4; }); }), "not up for the end");
        mock.with([&] { return mock.state = 2; });
        CHECK(until([&] { return h->state().kind == HotspotState::On; }), "not On for the end");
        h.reset();
        CHECK(mock.with([&] { return mock.deactivated; }) == 3, "not ended with the program");
    }
    {
        /* Refused, as polkit would. */
        mock.with([&] { return mock.refuse = true; });
        Hotspot h;
        h.set(true, "Defeatist-ABCD", "pass word1");
        CHECK(until([&] { return h.state().kind == HotspotState::Failed; }), "not Failed");
        CHECK(h.state().error.find("Not authorized") != std::string::npos, "said %s", h.state().error.c_str());
        mock.with([&] { return mock.refuse = false; });
    }
    {
        /* A Wi-Fi that cannot be an access point. */
        mock.with([&] { return mock.caps = 0x10; });
        Hotspot h;
        CHECK(until([&] { return h.state().kind == HotspotState::CannotHost; }), "not CannotHost: %d", h.state().kind);
    }
    mock.quit = true;
    t.join();
    {
        Hotspot h;
        CHECK(until([&] { return h.state().kind == HotspotState::NoManager; }), "NetworkManager is gone and it has not seen");
    }
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    compat_log_level = std::getenv("DEFEATIST_LOG") ? ESP_LOG_INFO : ESP_LOG_NONE;
    if (argc == 2 && !std::strcmp(argv[1], "--serve")) {
        const char* a = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
        if (!a || !Mock::me().start(a)) return 1;
        Mock::me().up_at_once = true;
        Mock::me().run();
        return 0;
    }
    if (argc != 2) return 2;
    namespace fs = std::filesystem;
    char made[] = "/tmp/hotspot_check.XXXXXX";      /* bluetooth_check's reason */
    if (!mkdtemp(made)) return 1;
    const fs::path dir = made;
    const std::string address = "unix:path=" + (dir / "bus").string();
    std::ofstream(dir / "bus.conf") << "<busconfig><type>system</type><listen>" << address << "</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow user=\"*\"/><allow own=\"*\"/><allow send_type=\"method_call\"/><allow send_type=\"signal\"/>"
        "<allow send_requested_reply=\"true\"/><allow receive_type=\"method_call\"/><allow receive_type=\"signal\"/><allow receive_requested_reply=\"true\"/></policy></busconfig>";
    const pid_t daemon = fork();
    if (!daemon) {
        execl(argv[1], argv[1], "--nofork", ("--config-file=" + (dir / "bus.conf").string()).c_str(), nullptr);
        _exit(127);
    }
    if (until([&] { return fs::exists(dir / "bus"); })) {
        setenv("DBUS_SYSTEM_BUS_ADDRESS", address.c_str(), 1);
        checks(address);
    } else {
        CHECK(false, "no bus: what %s says is above", argv[1]);
    }
    kill(daemon, SIGTERM);
    waitpid(daemon, nullptr, 0);
    fs::remove_all(dir);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
