/* SPDX-License-Identifier: MIT */
#include "realtime.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <sched.h>
#include <sys/resource.h>
#include <systemd/sd-bus.h>

#include "esp_log.h"

namespace platform {
namespace {

const char* TAG = "realtime";

std::atomic<pid_t> s_thread{0};

/* The signal comes to the process, not to the thread that worked too long. */
void too_long(int) {
    const int e = errno;
    sched_param p{};
    if (const pid_t t = s_thread.exchange(0)) sched_setscheduler(t, SCHED_OTHER, &p);
    errno = e;
}

/* How long one may work without a rest: rtkit helps nobody without a limit, of
 * its choosing at most. */
bool limit(rlim_t most) {
    struct sigaction sa {};
    sa.sa_handler = too_long;
    sa.sa_flags = SA_RESTART;
    if (sigaction(SIGXCPU, &sa, nullptr) != 0) return false;
    rlimit r{};
    if (getrlimit(RLIMIT_RTTIME, &r) != 0) return false;
    r.rlim_max = std::min(r.rlim_max, most);
    r.rlim_cur = r.rlim_max / 2;
    return setrlimit(RLIMIT_RTTIME, &r) == 0;
}

} // namespace

bool ask_rtkit(pid_t thread) {
    constexpr const char *kName = "org.freedesktop.RealtimeKit1", *kPath = "/org/freedesktop/RealtimeKit1";
    sd_bus* bus = nullptr;
    int r = sd_bus_open_system(&bus);
    if (r >= 0) r = sd_bus_set_method_call_timeout(bus, 500000);
    int64_t most = 200000;
    int32_t top = kRealtime;
    if (r >= 0) r = sd_bus_get_property_trivial(bus, kName, kPath, kName, "RTTimeUSecMax", nullptr, 'x', &most);
    if (r >= 0) r = sd_bus_get_property_trivial(bus, kName, kPath, kName, "MaxRealtimePriority", nullptr, 'i', &top);
    if (r >= 0 && (most <= 0 || top < 1 || !limit(static_cast<rlim_t>(most)))) r = -EPERM;
    if (r >= 0) {
        s_thread = thread;
        r = sd_bus_call_method(bus, kName, kPath, kName, "MakeThreadRealtime", nullptr, nullptr, "tu",
                               static_cast<uint64_t>(thread), static_cast<uint32_t>(std::min(kRealtime, top)));
        if (r < 0) s_thread = 0;
    }
    if (r < 0) ESP_LOGI(TAG, "rtkit: %s", std::strerror(-r));
    sd_bus_flush_close_unref(bus);
    return r >= 0;
}

bool make_realtime(pid_t thread) {
    if (thread <= 0) return false;
    if (limit(200000)) {
        sched_param p{};
        p.sched_priority = kRealtime;
        s_thread = thread;
        if (sched_setscheduler(thread, SCHED_FIFO | SCHED_RESET_ON_FORK, &p) == 0) return true;
        s_thread = 0;
    }
    return ask_rtkit(thread);
}

} // namespace platform
