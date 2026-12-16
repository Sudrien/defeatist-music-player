/*
 * bluetooth_check.cpp -- pairing, against a BlueZ of this program's own on
 * a bus of its own, with a car, a speaker, a radio that wants a PIN and one
 * that does not answer.
 *
 *     bluetooth_check <dbus-daemon>
 *     bluetooth_check --serve [bluealsa]     on $DBUS_SYSTEM_BUS_ADDRESS, for
 *                                     screenshots.sh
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
#include <list>
#include <mutex>
#include <string>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "bluealsa.h"
#include "bluetooth.h"
#include "esp_log.h"

using platform::Bluetooth;
using platform::BtDevice;
using platform::BtNote;
using platform::BtPrompt;
using Clock = std::chrono::steady_clock;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const char* const kSink = "0000110b-0000-1000-8000-00805f9b34fb";
static const char* const kSource = "0000110a-0000-1000-8000-00805f9b34fb";
static const char* const kPhone = "0000111f-0000-1000-8000-00805f9b34fb";

/* ------------------------------------------------------------------ */
/* The other side                                                      */
/* ------------------------------------------------------------------ */

struct Dev {
    std::string path, name;
    enum How { Car, Speaker, Pin, Silent, Deaf } how;
    int paired = 0, trusted = 0, connected = 0, shown = 0;
    sd_bus_slot *slot = nullptr, *music = nullptr;
};

struct Adapter {
    int powered = 1, discoverable = 0, discovering = 0, pairable = 0;
    uint32_t discoverable_for = 0;
};

struct Mock {
    sd_bus* bus = nullptr;
    Adapter on;
    std::list<Dev> devs;
    std::string agent_bus, agent;
    std::vector<std::pair<Clock::time_point, std::function<void()>>> later;
    std::atomic<size_t> let_in{0};      /* how many things the car was let in for */
    std::atomic<bool> quit{false};

    static Mock& me() { static Mock m; return m; }
    std::mutex m;                       /* later's: the checks put things in it */
    void in(int ms, std::function<void()> f) {
        std::lock_guard<std::mutex> l(m);
        later.emplace_back(Clock::now() + std::chrono::milliseconds(ms), std::move(f));
    }
    Dev* find(const char* path) { for (auto& d : devs) if (d.path == path) return &d; return nullptr; }

    static int uuids(sd_bus*, const char* path, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) {
        const Dev* d = me().find(path);
        if (!d) return sd_bus_message_append(m, "as", 2, kSource, kPhone);
        return d->how == Dev::Deaf ? sd_bus_message_append(m, "as", 0) : sd_bus_message_append(m, "as", 1, kSink);
    }
    static int name(sd_bus*, const char* path, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) {
        const Dev* d = me().find(path);
        return sd_bus_message_append(m, "s", d ? d->name.c_str() : "cardputer");
    }
    static int changed(sd_bus* b, const char* path, const char* what, const char* property, sd_bus_message* m, void* u, sd_bus_error*) {
        const int r = sd_bus_message_read(m, "b", u);
        if (r >= 0) sd_bus_emit_properties_changed(b, path, what, property, nullptr);
        return r;
    }
    static int owner(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void* u, sd_bus_error*) {
        return sd_bus_message_append(m, "o", static_cast<Dev*>(u)->path.c_str());
    }
    static int is_music(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) {
        return sd_bus_message_append(m, "s", kSource);
    }

    void tell(Dev& d, const char* property) { sd_bus_emit_properties_changed(bus, d.path.c_str(), "org.bluez.Device1", property, nullptr); }

    void show(Dev& d) {
        static const sd_bus_vtable v[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Name", "s", &Mock::name, 0, 0),
            SD_BUS_PROPERTY("Alias", "s", &Mock::name, 0, 0),
            SD_BUS_PROPERTY("UUIDs", "as", &Mock::uuids, 0, 0),
            SD_BUS_PROPERTY("Paired", "b", nullptr, offsetof(Dev, paired), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
            SD_BUS_WRITABLE_PROPERTY("Trusted", "b", nullptr, &Mock::changed, offsetof(Dev, trusted), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_PROPERTY("Connected", "b", nullptr, offsetof(Dev, connected), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
            SD_BUS_METHOD("Pair", "", "", &Mock::on_device, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Connect", "", "", &Mock::on_device, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Disconnect", "", "", &Mock::on_device, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("ConnectProfile", "s", "", &Mock::on_device, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        if (d.slot) return;
        sd_bus_add_object_vtable(bus, &d.slot, d.path.c_str(), "org.bluez.Device1", v, &d);
        sd_bus_emit_object_added(bus, d.path.c_str());
    }

    void music(Dev& d, bool on) {
        static const sd_bus_vtable v[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Device", "o", &Mock::owner, 0, 0),
            SD_BUS_PROPERTY("UUID", "s", &Mock::is_music, 0, 0),
            SD_BUS_VTABLE_END,
        };
        const std::string at = d.path + "/sep1/fd0";
        if (on && !d.music) {
            sd_bus_add_object_vtable(bus, &d.music, at.c_str(), "org.bluez.MediaTransport1", v, &d);
            sd_bus_emit_object_added(bus, at.c_str());
        } else if (!on && d.music) {
            sd_bus_emit_object_removed(bus, at.c_str());
            d.music = sd_bus_slot_unref(d.music);
        }
        d.connected = on;
        tell(d, "Connected");
    }

    static int kind(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) {
        return sd_bus_message_append(m, "s", "A2DP-source");
    }
    /* One of bluez-alsa's PCMs, as far as it is listed. */
    void bluealsa(const char* path) {
        static const sd_bus_vtable v[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Transport", "s", &Mock::kind, 0, 0),
            SD_BUS_VTABLE_END,
        };
        sd_bus_add_object_manager(bus, nullptr, "/org/bluealsa");
        sd_bus_add_object_vtable(bus, nullptr, path, "org.bluealsa.PCM1", v, this);
    }

    /* To the agent; `then` gets whether it said yes, and what. */
    struct Asked { Mock* m; std::function<void(bool, sd_bus_message*)> then; };
    template <class... A> void ask(const char* method, std::function<void(bool, sd_bus_message*)> then, const char* types, A... a) {
        if (agent.empty()) return then(false, nullptr);
        auto* k = new Asked{this, std::move(then)};
        sd_bus_call_method_async(bus, nullptr, agent_bus.c_str(), agent.c_str(), "org.bluez.Agent1", method,
                                 [](sd_bus_message* m, void* u, sd_bus_error*) {
                                     auto* x = static_cast<Asked*>(u);
                                     x->then(!sd_bus_message_is_method_error(m, nullptr), m);
                                     delete x;
                                     return 0;
                                 }, k, types, a...);
    }

    /* A car asks for each thing, the way BlueZ passes it on. */
    void come(Dev& d) {
        for (const char* what : {kSink, kPhone}) {
            const std::string w = what;
            const auto in_ = [this, &d, w](bool ok, sd_bus_message*) {
                if (!ok) return;
                let_in++;
                if (w == kSink) music(d, true);
            };
            if (d.trusted) in_(true, nullptr);
            else ask("AuthorizeService", in_, "os", d.path.c_str(), what);
        }
    }

    static int on_device(sd_bus_message* m, void* u, sd_bus_error* e) {
        Mock& k = me();
        Dev& d = *static_cast<Dev*>(u);
        const std::string method = sd_bus_message_get_member(m);
        if (method == "Disconnect") {
            k.music(d, false);
            return sd_bus_reply_method_return(m, "");
        }
        if (method == "ConnectProfile") return sd_bus_error_set(e, "org.bluez.Error.NotAvailable", "br-connection-profile-unavailable");
        if (method == "Connect") {
            if (d.how == Dev::Silent) return sd_bus_error_set(e, "org.bluez.Error.Failed", "br-connection-page-timeout");
            if (d.how == Dev::Car) return sd_bus_error_set(e, "org.bluez.Error.InProgress", "br-connection-busy");
            if (d.how != Dev::Deaf) k.in(300, [&k, &d] { k.music(d, true); });
            return sd_bus_reply_method_return(m, "");
        }
        sd_bus_message_ref(m);
        const auto done = [&k, &d, m](bool ok, sd_bus_message*) {
            if (!ok) {
                sd_bus_reply_method_errorf(m, "org.bluez.Error.AuthenticationFailed", "Authentication Failed");
            } else {
                d.paired = 1;
                k.tell(d, "Paired");
                sd_bus_reply_method_return(m, "");
                if (d.how == Dev::Car) k.in(1000, [&k, &d] { k.come(d); });
            }
            sd_bus_message_unref(m);
        };
        if (d.how == Dev::Car) {
            k.ask("RequestConfirmation", done, "ou", d.path.c_str(), uint32_t{42917});
        } else if (d.how == Dev::Pin) {
            k.ask("RequestPinCode", [done](bool ok, sd_bus_message* r) {
                const char* pin = "";
                if (ok) sd_bus_message_read(r, "s", &pin);
                done(ok && !std::strcmp(pin, "4821"), nullptr);
            }, "o", d.path.c_str());
        } else {
            k.in(200, [done] { done(true, nullptr); });
        }
        return 1;
    }

    static int on_adapter(sd_bus_message* m, void*, sd_bus_error*) {
        Mock& k = me();
        const std::string method = sd_bus_message_get_member(m);
        const auto tell = [&] { sd_bus_emit_properties_changed(k.bus, "/org/bluez/hci0", "org.bluez.Adapter1", "Discovering", nullptr); };
        if (method == "StartDiscovery") {
            k.on.discovering = 1;
            tell();
            int ms = 200;
            for (auto& d : k.devs) k.in(ms += 150, [&k, &d] { k.show(d); });
        } else if (method == "StopDiscovery") {
            k.on.discovering = 0;
            tell();
        } else if (method == "RemoveDevice") {
            const char* path = "";
            sd_bus_message_read(m, "o", &path);
            if (Dev* d = k.find(path)) {
                k.music(*d, false);
                d->paired = d->trusted = 0;
                sd_bus_emit_object_removed(k.bus, path);
                d->slot = sd_bus_slot_unref(d->slot);
            }
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int on_manager(sd_bus_message* m, void*, sd_bus_error*) {
        Mock& k = me();
        if (!std::strcmp(sd_bus_message_get_member(m), "RegisterAgent")) {
            const char *path = "", *can = "";
            sd_bus_message_read(m, "os", &path, &can);
            k.agent = path;
            k.agent_bus = sd_bus_message_get_sender(m);
        }
        return sd_bus_reply_method_return(m, "");
    }

    bool start(const std::string& address) {
        static const sd_bus_vtable adapter[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Alias", "s", &Mock::name, 0, 0),
            SD_BUS_PROPERTY("UUIDs", "as", &Mock::uuids, 0, 0),
            SD_BUS_WRITABLE_PROPERTY("Powered", "b", nullptr, &Mock::changed, offsetof(Adapter, powered), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_WRITABLE_PROPERTY("Discoverable", "b", nullptr, &Mock::changed, offsetof(Adapter, discoverable), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_WRITABLE_PROPERTY("DiscoverableTimeout", "u", nullptr, nullptr, offsetof(Adapter, discoverable_for), SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_WRITABLE_PROPERTY("Pairable", "b", nullptr, &Mock::changed, offsetof(Adapter, pairable), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_PROPERTY("Discovering", "b", nullptr, offsetof(Adapter, discovering), SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
            SD_BUS_METHOD("StartDiscovery", "", "", &Mock::on_adapter, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("StopDiscovery", "", "", &Mock::on_adapter, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("SetDiscoveryFilter", "a{sv}", "", &Mock::on_adapter, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RemoveDevice", "o", "", &Mock::on_adapter, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable manager[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_METHOD("RegisterAgent", "os", "", &Mock::on_manager, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RequestDefaultAgent", "o", "", &Mock::on_manager, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        const auto add = [&](const char* id, const char* n, Dev::How h) { Dev d{}; d.path = std::string("/org/bluez/hci0/dev_") + id; d.name = n; d.how = h; devs.push_back(d); };
        add("00_00_00_00_00_01", "Toyota Prius", Dev::Car);
        add("00_00_00_00_00_02", "Kitchen Speaker", Dev::Speaker);
        add("00_00_00_00_00_03", "Old Car Radio", Dev::Pin);
        add("00_00_00_00_00_04", "Speaker in the Attic", Dev::Silent);
        add("00_00_00_00_00_05", "A Keyboard", Dev::Deaf);
        return sd_bus_new(&bus) >= 0 && sd_bus_set_address(bus, address.c_str()) >= 0 && sd_bus_set_bus_client(bus, 1) >= 0 &&
               sd_bus_start(bus) >= 0 && sd_bus_add_object_manager(bus, nullptr, "/") >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/bluez", "org.bluez.AgentManager1", manager, this) >= 0 &&
               sd_bus_add_object_vtable(bus, nullptr, "/org/bluez/hci0", "org.bluez.Adapter1", adapter, &on) >= 0 &&
               sd_bus_request_name(bus, "org.bluez", 0) >= 0;
    }

    void run() {
        while (!quit) {
            while (sd_bus_process(bus, nullptr) > 0) {}
            std::vector<std::function<void()>> due;
            {
                std::lock_guard<std::mutex> l(m);
                for (size_t i = 0; i < later.size();) {
                    if (later[i].first > Clock::now()) { i++; continue; }
                    due.push_back(std::move(later[i].second));
                    later.erase(later.begin() + static_cast<std::ptrdiff_t>(i));
                }
            }
            for (const auto& f : due) f();
            sd_bus_wait(bus, 20000);
        }
        for (auto& d : devs) { sd_bus_slot_unref(d.music); sd_bus_slot_unref(d.slot); }
        sd_bus_flush_close_unref(bus);
    }
};

/* ------------------------------------------------------------------ */

template <class F> static bool until(F f, int ms = 8000) {
    for (int i = 0; i < ms / 10; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

static BtDevice device(const Bluetooth& b, const char* name) {
    for (const auto& d : b.state().devices) if (d.name == name) return d;
    return {};
}

static BtNote note(Bluetooth& b) {
    BtNote n = BtNote::None;
    std::string why;
    until([&] { return (n = b.take_note(why)) != BtNote::None; }, 12000);
    return n;
}

static bool prompted(const Bluetooth& b, BtPrompt::Kind k) { return until([&] { return b.state().prompt.kind == k; }); }

static void checks(const std::string& address) {
    Mock& mock = Mock::me();
    Bluetooth b;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!b.state().here, "there is a BlueZ before there is");
    CHECK(mock.start(address), "no pretend BlueZ");
    std::thread t([&] { mock.run(); });
    CHECK(until([&] { return b.state().here && b.state().powered; }), "it does not see BlueZ come");
    CHECK(b.state().music && b.state().alias == "cardputer", "what this is");
    b.search(true);
    CHECK(until([&] { return b.state().devices.size() == 5 && b.state().searching; }), "%zu found", b.state().devices.size());

    /* The car: a number, and then it comes by itself, for both. */
    b.pair(device(b, "Toyota Prius").path);
    CHECK(prompted(b, BtPrompt::Confirm) && b.state().prompt.number == "042917" && b.state().prompt.name == "Toyota Prius", "its number: %s", b.state().prompt.number.c_str());
    b.answer(b.state().prompt.id, true);
    CHECK(note(b) == BtNote::Connected, "the car");
    CHECK(until([&] { const auto d = device(b, "Toyota Prius"); return d.music && d.trusted && d.paired; }), "the car has no music");
    CHECK(mock.let_in.load() == 2, "let in for %zu of 2", mock.let_in.load());
    CHECK(b.state().prompt.kind == BtPrompt::None && b.state().busy.empty() && !b.state().searching, "something is left");

    /* Paired by the launcher, so not trusted, and asking while this runs. */
    b.disconnect(device(b, "Toyota Prius").path);
    CHECK(until([&] { return !device(b, "Toyota Prius").music; }), "it stays");
    mock.in(0, [&] { Dev& d = mock.devs.front(); d.trusted = 0; mock.tell(d, "Trusted"); mock.in(400, [&] { mock.come(d); }); });
    CHECK(until([&] { const auto d = device(b, "Toyota Prius"); return d.music && d.trusted; }), "turned away though it is paired");

    /* A no. */
    b.forget(device(b, "Toyota Prius").path);
    CHECK(until([&] { return device(b, "Toyota Prius").name.empty(); }), "it is not forgotten");
    b.search(true);
    CHECK(until([&] { return !device(b, "Toyota Prius").name.empty(); }), "it is not found again");
    b.pair(device(b, "Toyota Prius").path);
    CHECK(prompted(b, BtPrompt::Confirm), "not asked again");
    b.answer(b.state().prompt.id, false);
    CHECK(note(b) == BtNote::Refused && !device(b, "Toyota Prius").paired, "paired after a no");
    /* And then it is not let in. */
    const size_t before = mock.let_in.load();
    mock.in(0, [&] { mock.devs.front().trusted = 0; mock.come(mock.devs.front()); });
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(mock.let_in.load() == before, "let in without being paired");

    b.pair(device(b, "Kitchen Speaker").path);
    CHECK(note(b) == BtNote::Connected && device(b, "Kitchen Speaker").name.size(), "the speaker");
    CHECK(until([&] { return device(b, "Kitchen Speaker").music; }), "the speaker has no music");

    /* bluez-alsa has music by Bluetooth too, and will not say what; then it will. */
    b.disconnect(device(b, "Kitchen Speaker").path);
    until([&] { return !device(b, "Kitchen Speaker").music; });
    mock.in(0, [&] { sd_bus_request_name(mock.bus, "org.bluealsa", 0); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    b.connect(device(b, "Kitchen Speaker").path);
    CHECK(note(b) == BtNote::ConnectedElsewhere, "a bluez-alsa that does not answer is not seen");
    mock.in(0, [&] { mock.bluealsa("/org/bluealsa/hci0/dev_00_00_00_00_00_02/a2dpsrc/sink"); mock.bluealsa("/org/bluealsa/hci0/dev_00_00_00_00_00_01/hfpag/sink"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    {
        platform::BlueAlsaWatch w;
        const auto a = w.outputs();
        CHECK(a.size() == 1 && a[0] == "00:00:00:00:00:02", "%zu of bluez-alsa's, %s", a.size(), a.empty() ? "" : a[0].c_str());
        CHECK(w.outputs() == a, "asked again");
    }
    b.disconnect(device(b, "Kitchen Speaker").path);
    until([&] { return !device(b, "Kitchen Speaker").music; });
    b.connect(device(b, "Kitchen Speaker").path);
    CHECK(note(b) == BtNote::Connected, "one that does is no trouble");
    mock.in(0, [&] { sd_bus_release_name(mock.bus, "org.bluealsa"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    b.pair(device(b, "Old Car Radio").path);
    CHECK(prompted(b, BtPrompt::Type), "no PIN asked for");
    b.answer(b.state().prompt.id, true, "4821");
    CHECK(note(b) == BtNote::Connected, "the one with a PIN");

    b.pair(device(b, "Speaker in the Attic").path);
    CHECK(note(b) == BtNote::NoAnswer, "the one that does not answer");
    b.pair(device(b, "A Keyboard").path);
    CHECK(note(b) == BtNote::NoMusicThere, "the one that plays no music");

    b.findable(true);
    CHECK(until([&] { return b.state().findable; }) && mock.on.discoverable_for == 180 && mock.on.pairable, "not to be found");
    b.power(false);
    CHECK(until([&] { return !b.state().powered; }), "not off");

    mock.quit = true;
    t.join();
    CHECK(until([&] { return !b.state().here; }), "BlueZ is gone and it has not seen");
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    compat_log_level = std::getenv("DEFEATIST_LOG") ? ESP_LOG_INFO : ESP_LOG_NONE;
    if (argc >= 2 && !std::strcmp(argv[1], "--serve")) {
        const char* a = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
        if (!a || !Mock::me().start(a)) return 1;
        if (argc > 2) {
            Mock::me().bluealsa("/org/bluealsa/hci0/dev_00_00_00_00_00_02/a2dpsrc/sink");
            sd_bus_request_name(Mock::me().bus, "org.bluealsa", 0);
        }
        Mock::me().run();
        return 0;
    }
    if (argc != 2) return 2;
    namespace fs = std::filesystem;
    /* Not in the build folder: a socket's path has room for 107 characters,
     * and GitHub's runner has more than that before its name. */
    char made[] = "/tmp/bluetooth_check.XXXXXX";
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
