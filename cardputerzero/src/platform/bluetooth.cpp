/* SPDX-License-Identifier: MIT */
#include "bluetooth.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <poll.h>
#include <set>
#include <sys/eventfd.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>

#include "bluealsa.h"
#include "esp_log.h"

namespace platform {
namespace {

const char* TAG = "bluetooth";
constexpr const char* kBlueZ = "org.bluez";
constexpr const char* kAgent = "/org/sudrien/defeatist/agent";
/* Bluetooth's numbers for "sends music" and "plays music" (A2DP). */
constexpr const char* kSource = "0000110a-0000-1000-8000-00805f9b34fb";
constexpr const char* kSink = "0000110b-0000-1000-8000-00805f9b34fb";
/* src: chosen. A car is on its way back within a second or two of being
 * paired; if both ends call at once, neither gets through. */
constexpr int kLetItComeMs = 2500;
constexpr int kSettleMs = 1500;
constexpr int kSearchMs = 30000;

using Clock = std::chrono::steady_clock;

struct Object {
    std::map<std::string, std::string> text;
    std::map<std::string, bool> flag;
    std::set<std::string> uuids;
    int rssi = -999;
    bool adapter = false, device = false, transport = false;
};

/* One a{sv}, what is wanted of it. */
int read_properties(sd_bus_message* m, Object& o) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = nullptr, *type = nullptr;
        char kind = 0;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0 || (r = sd_bus_message_peek_type(m, &kind, &type)) < 0) return r;
        const std::string k = key, t = type ? type : "";
        if (t == "s" || t == "o") {
            const char* v = nullptr;
            if ((r = sd_bus_message_read(m, "v", t.c_str(), &v)) < 0) return r;
            o.text[k] = v;
        } else if (t == "b") {
            int v = 0;
            if ((r = sd_bus_message_read(m, "v", "b", &v)) < 0) return r;
            o.flag[k] = v;
        } else if (t == "n") {
            int16_t v = 0;
            if ((r = sd_bus_message_read(m, "v", "n", &v)) < 0) return r;
            if (k == "RSSI") o.rssi = v;
        } else if (t == "as" && k == "UUIDs") {
            if ((r = sd_bus_message_enter_container(m, 'v', "as")) < 0 || (r = sd_bus_message_enter_container(m, 'a', "s")) < 0) return r;
            for (const char* v = nullptr; (r = sd_bus_message_read(m, "s", &v)) > 0;) o.uuids.insert(v);
            if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
        } else if ((r = sd_bus_message_skip(m, "v")) < 0) {
            return r;
        }
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    return r < 0 ? r : sd_bus_message_exit_container(m);
}

/* GetManagedObjects' a{oa{sa{sv}}}. */
int read_objects(sd_bus_message* m, std::map<std::string, Object>& out) {
    int r = sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}")) > 0) {
        const char* path = nullptr;
        if ((r = sd_bus_message_read(m, "o", &path)) < 0 || (r = sd_bus_message_enter_container(m, 'a', "{sa{sv}}")) < 0) return r;
        Object o;
        while ((r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
            const char* what = nullptr;
            if ((r = sd_bus_message_read(m, "s", &what)) < 0) return r;
            const std::string w = what;
            const bool a = w == "org.bluez.Adapter1", d = w == "org.bluez.Device1", t = w == "org.bluez.MediaTransport1";
            o.adapter |= a;
            o.device |= d;
            o.transport |= t;
            if ((r = a || d || t ? read_properties(m, o) : sd_bus_message_skip(m, "a{sv}")) < 0) return r;
            if ((r = sd_bus_message_exit_container(m)) < 0) return r;
        }
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
        if (o.adapter || o.device || o.transport) out[path] = std::move(o);
    }
    return r;
}

} // namespace

struct Bluetooth::Impl {
    using Reply = std::function<void(sd_bus_message*, const sd_bus_error*)>;
    struct Call { Impl* of; Reply reply; };
    struct Later { Clock::time_point at; std::function<void()> what; };

    /* Asked for from outside, and said to it. */
    mutable std::mutex mutex;
    std::vector<std::function<void()>> asked;
    BtState state;
    BtNote note = BtNote::None;
    std::string detail;

    std::atomic<bool> quit{false};
    int wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    std::thread thread;

    /* The thread's. */
    sd_bus* bus = nullptr;
    std::list<Call> calls;
    std::vector<Later> later;
    std::map<std::string, Object> objects;
    std::string adapter;
    bool stale = true, asking = false, agent = false;
    Clock::time_point looked{};
    std::set<std::string> let_in;       /* paired here since this began */
    sd_bus_message* question = nullptr;
    BtPrompt prompt;
    std::string prompt_path;
    uint32_t prompts = 0, search = 0;

    void ask(std::function<void()> f) {
        {
            std::lock_guard<std::mutex> l(mutex);
            asked.push_back(std::move(f));
        }
        const uint64_t one = 1;
        (void)!write(wake, &one, sizeof one);
    }

    void in(int ms, std::function<void()> f) { later.push_back({Clock::now() + std::chrono::milliseconds(ms), std::move(f)}); }

    /* A method, its arguments put in by `fill`. */
    void call(const std::string& path, const char* what, const char* method, int sec,
              const std::function<int(sd_bus_message*)>& fill, Reply reply) {
        sd_bus_message* m = nullptr;
        int r = sd_bus_message_new_method_call(bus, &m, kBlueZ, path.c_str(), what, method);
        if (r >= 0 && fill) r = fill(m);
        if (r >= 0) {
            calls.push_back({this, std::move(reply)});
            r = sd_bus_call_async(bus, nullptr, m, &Impl::on_reply, &calls.back(), static_cast<uint64_t>(sec) * 1000000);
            if (r < 0) calls.pop_back();
        }
        if (r < 0) ESP_LOGW(TAG, "%s: %s", method, std::strerror(-r));
        sd_bus_message_unref(m);
    }

    static int on_reply(sd_bus_message* m, void* user, sd_bus_error*) {
        auto* c = static_cast<Call*>(user);
        Impl* me = c->of;
        const Reply reply = std::move(c->reply);
        me->calls.remove_if([c](const Call& x) { return &x == c; });
        const sd_bus_error* e = sd_bus_message_get_error(m);
        if (e) ESP_LOGI(TAG, "%s: %s", e->name ? e->name : "?", e->message ? e->message : "");
        if (reply) reply(m, e);
        me->stale = true;
        return 0;
    }

    void set_flag(const std::string& path, const char* what, const char* name, bool on, Reply reply = {}) {
        call(path, "org.freedesktop.DBus.Properties", "Set", 20,
             [&](sd_bus_message* m) { return sd_bus_message_append(m, "ssv", what, name, "b", static_cast<int>(on)); }, std::move(reply));
    }

    void trust(const std::string& path) {
        const auto o = objects.find(path);
        if (o != objects.end() && !o->second.flag["Trusted"]) set_flag(path, "org.bluez.Device1", "Trusted", true);
    }

    void say(BtNote n, const std::string& why = "") {
        std::lock_guard<std::mutex> l(mutex);
        note = n;
        detail = why;
    }
    void busy(const std::string& path) {
        std::lock_guard<std::mutex> l(mutex);
        state.busy = path;
    }
    /* BlueZ's reasons, from its src/error.c and lib/bluetooth/hci.h's words. */
    void say(const sd_bus_error* e) {
        const std::string name = e->name ? e->name : "", why = e->message ? e->message : "";
        const auto has = [&](const char* s) { return name.find(s) != std::string::npos || why.find(s) != std::string::npos; };
        say(has("profile-unavailable") || has("No more profiles") || has("NotAvailable") ? BtNote::NoMusicHere
            : has("timeout") || has("Timeout") || has("Host is down") || has("NoReply") || has("page-timeout") || has("ConnectionAttemptFailed")
                ? BtNote::NoAnswer
            : has("Rejected") || has("refused") || has("AuthenticationFailed") || has("AuthenticationCanceled") || has("NotAuthorized")
                ? BtNote::Refused
                : BtNote::Failed, why.empty() ? name : why);
    }

    bool has_music(const std::string& path) const {
        return std::any_of(objects.begin(), objects.end(), [&](const auto& o) {
            const auto d = o.second.text.find("Device");
            return o.second.transport && d != o.second.text.end() && d->second == path;
        });
    }

    /* ---- what is asked of it ---- */

    void pair(const std::string& path) {
        busy(path);
        discover(false);
        call(path, "org.bluez.Device1", "Pair", 90, nullptr, [this, path](sd_bus_message*, const sd_bus_error* e) {
            if (e && !sd_bus_error_has_name(e, "org.bluez.Error.AlreadyExists")) {
                busy("");
                return say(e);
            }
            let_in.insert(path);
            trust(path);
            in(kLetItComeMs, [this, path] { connect(path); });
        });
    }

    void connect(const std::string& path) {
        if (has_music(path)) return came(path);
        busy(path);
        let_in.insert(path);
        trust(path);
        call(path, "org.bluez.Device1", "Connect", 45, nullptr, [this, path](sd_bus_message*, const sd_bus_error* e) {
            /* It may be halfway here by itself; and some are connected, only
             * not for this. */
            const std::string name = e && e->name ? e->name : "", why = e && e->message ? e->message : "";
            if (e && name.find("InProgress") == std::string::npos && name.find("AlreadyConnected") == std::string::npos &&
                why.find("busy") == std::string::npos) {
                if (has_music(path)) return came(path);
                busy("");
                return say(e);
            }
            in(kSettleMs, [this, path] {
                if (has_music(path)) return came(path);
                call(path, "org.bluez.Device1", "ConnectProfile", 45,
                     [](sd_bus_message* m) { return sd_bus_message_append(m, "s", kSink); },
                     [this, path](sd_bus_message*, const sd_bus_error* x) {
                         if (!x || has_music(path) || (x->name && std::strstr(x->name, "AlreadyConnected"))) return came(path);
                         busy("");
                         const auto o = objects.find(path);
                         const auto a = objects.find(adapter);
                         if (a != objects.end() && !a->second.uuids.count(kSource)) say(BtNote::NoMusicHere);
                         else if (o != objects.end() && !o->second.uuids.count(kSink)) say(BtNote::NoMusicThere);
                         else say(x);
                     });
            });
        });
    }

    void came(const std::string&) {
        busy("");
        std::vector<std::string> theirs;
        const BlueAlsa b = bluealsa_outputs(bus, theirs);
        ESP_LOGI(TAG, "connected; bluez-alsa %s", b == BlueAlsa::Absent ? "does not run" : b == BlueAlsa::Denied ? "does not answer" : theirs.empty() ? "has no music" : "has the music");
        say(b == BlueAlsa::Denied ? BtNote::ConnectedElsewhere : BtNote::Connected);
    }

    void discover(bool on) {
        const uint32_t mine = ++search;
        if (adapter.empty()) return;
        if (!on) return call(adapter, "org.bluez.Adapter1", "StopDiscovery", 20, nullptr, {});
        /* Cars and speakers are in the old kind; the new is full of tags and
         * lamps. */
        call(adapter, "org.bluez.Adapter1", "SetDiscoveryFilter", 20,
             [](sd_bus_message* m) { return sd_bus_message_append(m, "a{sv}", 1, "Transport", "s", "bredr"); }, {});
        call(adapter, "org.bluez.Adapter1", "StartDiscovery", 20, nullptr, [this](sd_bus_message*, const sd_bus_error* e) { if (e) say(e); });
        in(kSearchMs, [this, mine] { if (search == mine) discover(false); });
    }

    void findable(bool on) {
        if (adapter.empty()) return;
        if (on) {
            set_flag(adapter, "org.bluez.Adapter1", "Pairable", true);
            call(adapter, "org.freedesktop.DBus.Properties", "Set", 20, [](sd_bus_message* m) {
                return sd_bus_message_append(m, "ssv", "org.bluez.Adapter1", "DiscoverableTimeout", "u", uint32_t{180});
            }, {});
        }
        set_flag(adapter, "org.bluez.Adapter1", "Discoverable", on, [this](sd_bus_message*, const sd_bus_error* e) { if (e) say(e); });
    }

    /* ---- what it is asked: org.bluez.Agent1 ---- */

    void drop_question() {
        question = sd_bus_message_unref(question);
        prompt = {};
        prompt_path.clear();
        publish();
    }

    int put(sd_bus_message* m, BtPrompt::Kind kind, const std::string& path, const std::string& number) {
        if (question) {
            sd_bus_reply_method_errorf(question, "org.bluez.Error.Canceled", "another came");
            question = sd_bus_message_unref(question);
        }
        const auto o = objects.find(path);
        prompt = {kind, o == objects.end() ? "?" : name_of(path, o->second), number, ++prompts};
        prompt_path = path;
        if (kind != BtPrompt::Show) question = sd_bus_message_ref(m);
        publish();
        return kind == BtPrompt::Show ? sd_bus_reply_method_return(m, "") : 1;
    }

    static int on_agent(sd_bus_message* m, void* user, sd_bus_error* error) {
        auto* me = static_cast<Impl*>(user);
        const std::string method = sd_bus_message_get_member(m);
        const char *path = "", *text = "";
        uint32_t key = 0;
        uint16_t typed = 0;
        char number[16] = "";
        ESP_LOGI(TAG, "asked: %s", method.c_str());
        if (method == "Release" || method == "Cancel") {
            if (method == "Release") me->agent = false;
            me->drop_question();
            return sd_bus_reply_method_return(m, "");
        }
        int r = 0;
        if (method == "RequestConfirmation") {
            if ((r = sd_bus_message_read(m, "ou", &path, &key)) < 0) return r;
            std::snprintf(number, sizeof number, "%06u", key);
            return me->put(m, BtPrompt::Confirm, path, number);
        }
        if (method == "DisplayPasskey") {
            if ((r = sd_bus_message_read(m, "ouq", &path, &key, &typed)) < 0) return r;
            std::snprintf(number, sizeof number, "%06u", key);
            return me->put(m, BtPrompt::Show, path, number);
        }
        if (method == "DisplayPinCode") {
            if ((r = sd_bus_message_read(m, "os", &path, &text)) < 0) return r;
            return me->put(m, BtPrompt::Show, path, text);
        }
        if (method == "AuthorizeService") {
            if ((r = sd_bus_message_read(m, "os", &path, &text)) < 0) return r;
            const auto o = me->objects.find(path);
            const bool ok = me->let_in.count(path) || (o != me->objects.end() && o->second.flag["Paired"]);
            ESP_LOGI(TAG, "%s wants %s: %s", path, text, ok ? "yes" : "no");
            if (!ok) return sd_bus_error_set(error, "org.bluez.Error.Rejected", "not paired");
            me->trust(path);
            return sd_bus_reply_method_return(m, "");
        }
        if ((r = sd_bus_message_read(m, "o", &path)) < 0) return r;
        return me->put(m, method == "RequestAuthorization" ? BtPrompt::Allow : BtPrompt::Type, path, "");
    }

    void answer(uint32_t id, bool yes, const std::string& text) {
        if (id != prompt.id) return;
        if (question && !yes) {
            sd_bus_reply_method_errorf(question, "org.bluez.Error.Rejected", "no");
        } else if (question) {
            let_in.insert(prompt_path);
            const std::string method = sd_bus_message_get_member(question);
            if (method == "RequestPinCode") sd_bus_reply_method_return(question, "s", text.c_str());
            else if (method == "RequestPasskey") sd_bus_reply_method_return(question, "u", static_cast<uint32_t>(std::strtoul(text.c_str(), nullptr, 10)));
            else sd_bus_reply_method_return(question, "");
        }
        drop_question();
    }

    /* ---- keeping up with it ---- */

    static std::string name_of(const std::string& path, const Object& o) {
        for (const char* k : {"Alias", "Name", "Address"}) if (const auto t = o.text.find(k); t != o.text.end() && !t->second.empty()) return t->second;
        return path;
    }

    void publish() {
        BtState s;
        const auto flag = [](const Object& o, const char* k) { const auto f = o.flag.find(k); return f != o.flag.end() && f->second; };
        if (const auto a = objects.find(adapter); a != objects.end()) {
            s.here = true;
            s.powered = flag(a->second, "Powered");
            s.findable = flag(a->second, "Discoverable");
            s.searching = flag(a->second, "Discovering");
            s.music = a->second.uuids.count(kSource);
            s.alias = name_of("", a->second);
        }
        for (const auto& [path, o] : objects) {
            if (!o.device || path.rfind(adapter + "/", 0) != 0) continue;
            const bool paired = flag(o, "Paired");
            /* One that has not said its name is of no use in a list. */
            if (!paired && !o.text.count("Name")) continue;
            s.devices.push_back({path, name_of(path, o), paired, flag(o, "Trusted"), flag(o, "Connected"), o.uuids.count(kSink) != 0, has_music(path), o.rssi});
        }
        /* Not by strength: rows would change places under the cursor. */
        std::stable_sort(s.devices.begin(), s.devices.end(), [](const BtDevice& a, const BtDevice& b) {
            return a.paired != b.paired ? a.paired : strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        s.prompt = prompt;
        std::lock_guard<std::mutex> l(mutex);
        s.busy = state.busy;
        state = std::move(s);
    }

    void look() {
        stale = false;
        asking = true;
        looked = Clock::now();
        call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", 20, nullptr, [this](sd_bus_message* m, const sd_bus_error* e) {
            asking = false;
            objects.clear();
            if (!e) if (const int r = read_objects(m, objects); r < 0) ESP_LOGW(TAG, "what BlueZ has: %s", std::strerror(-r));
            adapter.clear();
            for (const auto& [path, o] : objects) if (o.adapter && adapter.empty()) adapter = path;
            /* Paired by the car's asking, with a yes here. */
            for (const auto& path : let_in) {
                const auto o = objects.find(path);
                if (o != objects.end() && o->second.flag["Paired"]) trust(path);
            }
            /* A number shown for the other side to type has done its work. */
            if (prompt.kind == BtPrompt::Show) {
                const auto o = objects.find(prompt_path);
                if (o == objects.end() || o->second.flag["Paired"]) prompt = {};
            }
            if (!adapter.empty() && !agent) be_agent();
            publish();
        });
    }

    void be_agent() {
        agent = true;
        call("/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", 20,
             [](sd_bus_message* m) { return sd_bus_message_append(m, "os", kAgent, "KeyboardDisplay"); },
             [this](sd_bus_message*, const sd_bus_error* e) {
                 if (e && !sd_bus_error_has_name(e, "org.bluez.Error.AlreadyExists")) return;
                 /* Before the launcher's, until this ends. */
                 call("/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", 20,
                      [](sd_bus_message* m) { return sd_bus_message_append(m, "o", kAgent); }, {});
             });
    }

    static int on_change(sd_bus_message* m, void* user, sd_bus_error*) {
        auto* me = static_cast<Impl*>(user);
        me->stale = true;
        if (sd_bus_message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged")) {
            me->agent = false;          /* BlueZ went, or came */
            me->drop_question();
        }
        return 0;
    }

    bool open() {
        static const sd_bus_vtable vtable[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_METHOD("Release", "", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Cancel", "", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RequestPinCode", "o", "s", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RequestPasskey", "o", "u", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("DisplayPinCode", "os", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("DisplayPasskey", "ouq", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RequestConfirmation", "ou", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("RequestAuthorization", "o", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("AuthorizeService", "os", "", &Impl::on_agent, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        int r = sd_bus_open_system(&bus);
        if (r >= 0) r = sd_bus_add_object_vtable(bus, nullptr, kAgent, "org.bluez.Agent1", vtable, this);
        if (r >= 0) r = sd_bus_add_match_async(bus, nullptr, "type='signal',sender='org.bluez'", &Impl::on_change, nullptr, this);
        if (r >= 0) r = sd_bus_add_match_async(bus, nullptr, "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'",
                                               &Impl::on_change, nullptr, this);
        if (r < 0) ESP_LOGI(TAG, "no system bus: %s", std::strerror(-r));
        return r >= 0;
    }

    void close() {
        question = sd_bus_message_unref(question);
        bus = sd_bus_close_unref(bus);
        calls.clear();
        later.clear();
        objects.clear();
        adapter.clear();
        prompt = {};
        agent = asking = false;
        stale = true;
        publish();
    }

    void run() {
        while (!quit) {
            if (open()) while (!quit && step()) {}
            close();
            pollfd p = {wake, POLLIN, 0};
            for (int i = 0; i < 50 && !quit; i++) poll(&p, 1, 100);
        }
    }

    bool step() {
        for (int r; (r = sd_bus_process(bus, nullptr)) != 0;) if (r < 0) return false;
        uint64_t n;
        (void)!read(wake, &n, sizeof n);
        std::vector<std::function<void()>> todo;
        {
            std::lock_guard<std::mutex> l(mutex);
            todo.swap(asked);
        }
        for (const auto& f : todo) f();
        const auto now = Clock::now();
        for (size_t i = 0; i < later.size();) {
            if (later[i].at > now) {
                i++;
                continue;
            }
            const auto f = std::move(later[i].what);
            later.erase(later.begin() + static_cast<std::ptrdiff_t>(i));
            f();
        }
        /* Looked at whole, and not more than five times a second: while it
         * searches, something changes all the time. */
        if (stale && !asking && now - looked > std::chrono::milliseconds(200)) look();

        uint64_t until = 0;
        int ms = 1000;
        if (stale || !later.empty()) ms = 50;
        if (sd_bus_get_timeout(bus, &until) >= 0 && until != UINT64_MAX) ms = std::min(ms, 100);
        const int events = sd_bus_get_events(bus);
        pollfd p[2] = {{sd_bus_get_fd(bus), static_cast<short>(events < 0 ? POLLIN : events), 0}, {wake, POLLIN, 0}};
        poll(p, 2, ms);
        return true;
    }
};

Bluetooth::Bluetooth() : impl_(std::make_unique<Impl>()) {
    impl_->thread = std::thread([this] { impl_->run(); });
}

Bluetooth::~Bluetooth() {
    impl_->quit = true;
    impl_->ask([] {});
    impl_->thread.join();
    ::close(impl_->wake);
}

BtState Bluetooth::state() const {
    std::lock_guard<std::mutex> l(impl_->mutex);
    return impl_->state;
}

BtNote Bluetooth::take_note(std::string& detail) {
    std::lock_guard<std::mutex> l(impl_->mutex);
    const BtNote n = impl_->note;
    detail = impl_->detail;
    impl_->note = BtNote::None;
    return n;
}

void Bluetooth::power(bool on) {
    impl_->ask([i = impl_.get(), on] {
        if (!i->adapter.empty()) i->set_flag(i->adapter, "org.bluez.Adapter1", "Powered", on, [i](sd_bus_message*, const sd_bus_error* e) { if (e) i->say(e); });
    });
}
void Bluetooth::findable(bool on) { impl_->ask([i = impl_.get(), on] { i->findable(on); }); }
void Bluetooth::search(bool on) { impl_->ask([i = impl_.get(), on] { i->discover(on); }); }
void Bluetooth::pair(const std::string& path) { impl_->ask([i = impl_.get(), path] { i->pair(path); }); }
void Bluetooth::connect(const std::string& path) { impl_->ask([i = impl_.get(), path] { i->connect(path); }); }
void Bluetooth::disconnect(const std::string& path) {
    impl_->ask([i = impl_.get(), path] { i->call(path, "org.bluez.Device1", "Disconnect", 20, nullptr, {}); });
}
void Bluetooth::forget(const std::string& path) {
    impl_->ask([i = impl_.get(), path] {
        i->let_in.erase(path);
        if (!i->adapter.empty()) {
            i->call(i->adapter, "org.bluez.Adapter1", "RemoveDevice", 20,
                    [&](sd_bus_message* m) { return sd_bus_message_append(m, "o", path.c_str()); },
                    [i](sd_bus_message*, const sd_bus_error* e) { if (e) i->say(e); });
        }
    });
}
void Bluetooth::answer(uint32_t id, bool yes, const std::string& text) {
    impl_->ask([i = impl_.get(), id, yes, text] { i->answer(id, yes, text); });
}

} // namespace platform
