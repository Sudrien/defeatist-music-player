/*
 * realtime_check.cpp -- a realtime thread: how rtkit is asked, by one that
 * answers in its place on a bus of our own, and that one which never rests is
 * put back and not the end of the program.
 *
 *     realtime_check <dbus-daemon>
 *
 * SPDX-License-Identifier: MIT
 */
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>

#include "realtime.h"

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

struct Kit {
    std::atomic<uint64_t> thread{0};
    std::atomic<uint32_t> priority{0};
    std::atomic<uint64_t> limit{0};
    std::atomic<bool> refuses{false}, stop{false}, up{false};
};

int make(sd_bus_message* m, void* data, sd_bus_error* e) {
    auto* k = static_cast<Kit*>(data);
    uint64_t t = 0;
    uint32_t p = 0;
    if (const int r = sd_bus_message_read(m, "tu", &t, &p); r < 0) return r;
    if (k->refuses) return sd_bus_error_set(e, SD_BUS_ERROR_ACCESS_DENIED, "no");
    rlimit l{};
    getrlimit(RLIMIT_RTTIME, &l);
    k->thread = t;
    k->priority = p;
    k->limit = l.rlim_max;
    return sd_bus_reply_method_return(m, "");
}
int most(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_message_append(m, "x", int64_t{150000}); }
int top(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_message_append(m, "i", int32_t{7}); }

const sd_bus_vtable kKit[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("MakeThreadRealtime", "tu", "", make, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RTTimeUSecMax", "x", most, 0, 0),
    SD_BUS_PROPERTY("MaxRealtimePriority", "i", top, 0, 0),
    SD_BUS_VTABLE_END,
};

void serve(Kit& k) {
    sd_bus* bus = nullptr;
    for (int i = 0; i < 100 && sd_bus_open_system(&bus) < 0; i++) usleep(50000);
    if (!bus) return;
    const char* name = "org.freedesktop.RealtimeKit1";
    sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/RealtimeKit1", name, kKit, &k);
    k.up = sd_bus_request_name(bus, name, 0) >= 0;
    while (!k.stop) if (sd_bus_process(bus, nullptr) <= 0) sd_bus_wait(bus, 20000);
    sd_bus_flush_close_unref(bus);
}

void never_rests() {
    std::atomic<pid_t> id{0};
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> n{0};
    std::thread t([&] {
        id = gettid();
        while (!stop) n++;
    });
    while (!id) usleep(1000);
    if (!platform::make_realtime(id)) {
        std::printf("no realtime threads here: not checked that one is put back\n");
    } else {
        for (int i = 0; i < 100 && sched_getscheduler(id) != SCHED_OTHER; i++) usleep(10000);
        CHECK(sched_getscheduler(id) == SCHED_OTHER, "it is still realtime");
        const uint64_t was = n;
        usleep(400000);
        CHECK(n > was, "it does not go on");
        /* One that rests stays. */
        std::atomic<pid_t> good{0};
        std::thread g([&] { good = gettid(); while (!stop) usleep(20000); });
        while (!good) usleep(1000);
        CHECK(platform::make_realtime(good), "not a second time");
        usleep(500000);
        CHECK((sched_getscheduler(good) & ~SCHED_RESET_ON_FORK) == SCHED_FIFO, "one that rests was put back");
        stop = true;
        g.join();
    }
    stop = true;
    t.join();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    char tmp[] = "/tmp/realtime_check.XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::filesystem::path dir = tmp;
    const std::string address = "unix:path=" + (dir / "bus").string();
    std::ofstream(dir / "bus.conf") << "<busconfig><type>system</type><listen>" << address << "</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow user=\"*\"/><allow own=\"*\"/><allow send_type=\"method_call\"/>"
        "<allow send_requested_reply=\"true\" send_type=\"method_return\"/><allow send_requested_reply=\"true\" send_type=\"error\"/>"
        "<allow receive_type=\"method_call\"/><allow receive_type=\"method_return\"/><allow receive_type=\"error\"/><allow receive_type=\"signal\"/>"
        "</policy></busconfig>";
    setenv("DBUS_SYSTEM_BUS_ADDRESS", address.c_str(), 1);

    CHECK(!platform::ask_rtkit(gettid()), "with no bus");
    const pid_t daemon = fork();
    if (daemon == 0) {
        execl(argv[1], argv[1], "--nofork", ("--config-file=" + (dir / "bus.conf").string()).c_str(), nullptr);
        _exit(127);
    }
    Kit k;
    std::thread server([&] { serve(k); });
    for (int i = 0; i < 200 && !k.up; i++) usleep(50000);
    CHECK(k.up, "no bus to test on");
    if (k.up) {
        CHECK(platform::ask_rtkit(gettid()), "it was refused");
        CHECK(k.thread == static_cast<uint64_t>(gettid()) && k.priority == 7, "it was asked for %llu, at %u", static_cast<unsigned long long>(k.thread), k.priority.load());
        CHECK(k.limit == 150000, "with a limit of %llu us", static_cast<unsigned long long>(k.limit));
        k.refuses = true;
        CHECK(!platform::ask_rtkit(gettid()), "a refusal was not seen");
    }
    k.stop = true;
    server.join();
    kill(daemon, SIGTERM);
    waitpid(daemon, nullptr, 0);
    never_rests();
    std::filesystem::remove_all(dir);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
