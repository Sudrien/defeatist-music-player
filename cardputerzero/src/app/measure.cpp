/* SPDX-License-Identifier: MIT */
#include "measure.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <spawn.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "decoder.h"
#include "esp_log.h"
#include "loudness.h"
#include "replaygain.h"

extern "C" char** environ;

namespace app {
namespace {

const char* TAG = "measure";
constexpr size_t kRemembered = 500;         /* src: chosen, ~1 KB each */

Measured of(const replaygain_t& r) {
    Measured m;
    m.known = r.loudness.present;
    m.gain_db = replaygain_gain_db(&r.loudness);
    if (r.waveform.present) m.wave.assign(r.waveform.level, r.waveform.level + r.waveform.columns);
    return m;
}

} // namespace

int measure_main(const char* path) {
    /* Not longer than who asked, and after everything else. */
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    setpriority(PRIO_PROCESS, 0, 19);
#ifdef SYS_ioprio_set
    syscall(SYS_ioprio_set, 1, 0, 3 << 13);         /* IOPRIO_CLASS_IDLE */
#endif
    compat_log_level = ESP_LOG_NONE;

    decoder_t* d = decoder_open(path);
    if (!d) return 1;
    const uint32_t stated = decoder_duration_sec(d);
    const auto l = std::make_unique<loudness_t>();
    loudness_reset(l.get());
    std::vector<int16_t> block(DECODER_MAX_INT16);
    decoder_info_t info{};
    int n;
    while ((n = decoder_read(d, block.data(), static_cast<int>(block.size()), &info)) > 0) {
        if (info.channels <= 0 || info.sample_rate <= 0) break;
        loudness_process(l.get(), block.data(), n, info.channels, static_cast<uint32_t>(info.sample_rate));
    }
    decoder_close(d);

    /* As player.c files it at the end of a play: nothing of one that broke
     * off, or that never was above the gate. */
    float lufs = 0, peak = 0;
    uint32_t blocks = 0;
    if (n < 0 || !loudness_finish(l.get(), &lufs, &peak, &blocks) || !blocks) return 1;
    const auto r = std::make_unique<replaygain_t>();
    replaygain_load(path, r.get());                 /* the rest of it stays */
    r->loudness = {true, lufs, peak, blocks};
    loudness_fade_t f{};
    if (loudness_fade(l.get(), lufs, &f)) {
        r->fade = {true, f.has_fade, f.start_ms, f.end_ms, f.total_ms, f.audio_end_ms, f.depth_lu};
    }
    static uint8_t env[LOUDNESS_ENV_COLUMNS];
    int columns = 0;
    loudness_envelope(l.get(), env, &columns);
    columns = std::min(columns, REPLAYGAIN_COLUMNS);
    if (columns > 1) {
        r->waveform.present = true;
        r->waveform.sec = stated ? stated : f.total_ms / 1000;
        r->waveform.columns = columns;
        std::memcpy(r->waveform.level, env, static_cast<size_t>(columns));
    }
    replaygain_write(path, r.get());                /* or not, on a read-only drive */

    const Measured m = of(*r);
    std::printf("%.4f ", static_cast<double>(m.gain_db));
    for (const uint8_t v : m.wave) std::printf("%02x", v);
    std::printf("\n");
    return std::fflush(stdout) ? 1 : 0;
}

Measurer::Measurer() : thread_([this] { run(); }) {}

Measurer::~Measurer() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void Measurer::want(std::vector<std::string> paths) {
    {
        std::lock_guard<std::mutex> l(m_);
        if (paths == wanted_) return;
        wanted_ = std::move(paths);
    }
    cv_.notify_all();
}

bool Measurer::find(const std::string& path, Measured& out) const {
    std::lock_guard<std::mutex> l(m_);
    const auto i = found_.find(path);
    if (i == found_.end()) return false;
    out = i->second;
    return true;
}

bool Measurer::still_wanted(const std::string& path) const {
    std::lock_guard<std::mutex> l(m_);
    return !quit_ && std::find(wanted_.begin(), wanted_.end(), path) != wanted_.end();
}

void Measurer::run() {
    std::unique_lock<std::mutex> l(m_);
    while (!quit_) {
        const auto next = std::find_if(wanted_.begin(), wanted_.end(), [this](const std::string& p) { return !found_.count(p); });
        if (next == wanted_.end()) {
            cv_.wait(l);
            continue;
        }
        const std::string path = *next;
        l.unlock();
        Measured m;
        const auto r = std::make_unique<replaygain_t>();
        bool done = replaygain_load(path.c_str(), r.get()) && r->loudness.present && r->waveform.present;
        if (done) m = of(*r);
        else done = measure(path, m);
        l.lock();
        if (!done) continue;                        /* ended: no longer wanted */
        if (found_.size() >= kRemembered) found_.clear();
        found_[path] = std::move(m);
    }
}

/* False if it was ended before it had an answer. */
bool Measurer::measure(const std::string& path, Measured& out) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) != 0) return true;
    posix_spawn_file_actions_t a;
    posix_spawn_file_actions_init(&a);
    posix_spawn_file_actions_adddup2(&a, fd[1], STDOUT_FILENO);
    char self[] = "/proc/self/exe", flag[] = "--measure";
    std::string arg = path;
    char* argv[] = {self, flag, arg.data(), nullptr};
    pid_t pid = 0;
    const int e = posix_spawn(&pid, self, &a, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&a);
    close(fd[1]);
    if (e != 0) {
        ESP_LOGW(TAG, "%s", std::strerror(e));
        close(fd[0]);
        return true;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::string said;
    bool ended = false;
    for (;;) {
        if (!ended && !still_wanted(path)) {
            kill(pid, SIGKILL);
            ended = true;
        }
        pollfd p = {fd[0], POLLIN, 0};
        const int r = poll(&p, 1, 100);
        if (r < 0 && errno != EINTR) break;
        if (r <= 0) continue;
        char b[4096];
        const ssize_t n = read(fd[0], b, sizeof b);
        if (n <= 0) break;
        said.append(b, static_cast<size_t>(n));
    }
    close(fd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (ended) return false;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        ESP_LOGW(TAG, "%s: not measured", path.c_str());
        return true;
    }
    char* at = nullptr;
    out.gain_db = std::strtof(said.c_str(), &at);
    out.known = at != said.c_str();
    if (*at == ' ') at++;
    for (unsigned v; std::sscanf(at, "%2x", &v) == 1; at += 2) out.wave.push_back(static_cast<uint8_t>(v));
    ESP_LOGI(TAG, "%s: %+.1f dB, in %.1f s", path.c_str(), static_cast<double>(out.gain_db),
             std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return true;
}

} // namespace app
