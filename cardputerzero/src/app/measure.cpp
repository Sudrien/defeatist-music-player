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

extern "C" {
#include "cbrseek.h"
#include "covertag.h"
#include "cuedir.h"
#include "folderart.h"
/* folderart.c asks the Tab5's cover cache first. There is none here. */
const uint8_t* mediacache_art(const char*, size_t* len) {
    if (len) *len = 0;
    return nullptr;
}
}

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

/* The seek table, as rg_take_index() and media_task have it: minimp3's own,
 * or a walk of an ADTS file that nothing else can seek. Its length too,
 * which an ADTS file may not say. */
void take_index(decoder_t* d, const char* file, replaygain_t& r, uint32_t& sec) {
    replaygain_index_t& x = r.index;
    if (x.present) return;
    if (decoder_index_extract(d, x.offset, x.sample, REPLAYGAIN_INDEX_MAX, REPLAYGAIN_INDEX_SPACING_SEC, &x.count, &x.spacing_sec)) {
        x.present = true;
    } else if (decoder_needs_table(d)) {
        FILE* f = std::fopen(file, "rb");
        if (!f) return;
        std::fseek(f, 0, SEEK_END);
        uint64_t frames = 0;
        uint32_t rate = 0;
        x.present = cbr_adts_walk(f, 0, std::ftell(f), STORAGE_IO_BACKGROUND, x.offset, x.sample, REPLAYGAIN_INDEX_MAX,
                                  REPLAYGAIN_INDEX_SPACING_SEC, &x.count, &x.spacing_sec, &frames, &rate);
        std::fclose(f);
        if (x.present && !sec && rate) sec = static_cast<uint32_t>((frames + rate / 2) / rate);
    }
    if (!x.present) x = {};
}

/* load_tags(), do_art() and beside_art(): the text, unless a sheet has it;
 * that there is no picture in the file, if there is none; and then the
 * one beside it, by name. Where one is in the file the Tab5 writes nothing. */
void take_tags(const char* path, const char* file, replaygain_t& r) {
    FILE* f = std::fopen(file, "rb");
    if (!f) return;
    if (id3_tags_t t{}; !r.tags.present && file == path && covertag_read_tags(f, STORAGE_IO_BACKGROUND, &t) == ESP_OK) {
        r.tags.present = true;
        std::memcpy(r.tags.title, t.title, sizeof t.title);
        std::memcpy(r.tags.artist, t.artist, sizeof t.artist);
        std::memcpy(r.tags.album, t.album, sizeof t.album);
    }
    uint8_t* img = nullptr;
    size_t len = 0;
    if (!r.art.present) {
        const esp_err_t e = covertag_extract_art(f, STORAGE_IO_BACKGROUND, &img, &len);
        std::free(img);
        r.art.present = e == ESP_ERR_NOT_FOUND || e == ESP_ERR_NOT_SUPPORTED;
        r.art.has_art = false;
    }
    std::fclose(f);
    if (!r.art.present || r.art.has_art) return;
    if (r.art.ext[0]) {
        const bool there = folderart_load_named(file, r.art.ext, &img, &len) == ESP_OK;
        std::free(img);
        if (there) return;
        r.art.ext[0] = 0;
    }
    const char* name = nullptr;
    if (folderart_load(file, path, &img, &len, &name) == ESP_OK && name && std::strlen(name) < sizeof r.art.ext) {
        std::strcpy(r.art.ext, name);
    }
    std::free(img);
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

    const auto r = std::make_unique<replaygain_t>();
    replaygain_load(path, r.get());                 /* what is there already stays */
    const uint32_t track = r->audio_track.id;
    decoder_t* d = decoder_open_track(path, nullptr, track);
    if (!d) return 1;
    char real[1024];
    const char* file = cuedir_file_of(path, real, sizeof real);
    uint32_t sec = decoder_duration_sec(d);
    take_index(d, file, *r, sec);
    const auto l = std::make_unique<loudness_t>();
    loudness_reset(l.get());
    std::vector<int16_t> block(DECODER_MAX_INT16);
    decoder_info_t info{}, first{};
    uint64_t samples = 0;
    int n;
    while ((n = decoder_read(d, block.data(), static_cast<int>(block.size()), &info)) > 0) {
        if (info.channels <= 0 || info.sample_rate <= 0) break;
        if (!samples) {
            first = info;
            decoder_cue_start_t c{};
            if (decoder_cue_start_found(d, &c)) r->cue_start = {true, c.sec, c.off, c.cs, c.sample};
        }
        samples += static_cast<uint64_t>(n / info.channels);
        loudness_process(l.get(), block.data(), n, info.channels, static_cast<uint32_t>(info.sample_rate));
    }
    decoder_close(d);

    /* As player.c files all of this by the end of a play: nothing of one that broke
     * off, or that never was above the gate. */
    float lufs = 0, peak = 0;
    uint32_t blocks = 0;
    if (n < 0 || !loudness_finish(l.get(), &lufs, &peak, &blocks) || !blocks) return 1;
    r->loudness = {true, lufs, peak, blocks};
    loudness_fade_t f{};
    if (loudness_fade(l.get(), lufs, &f)) {
        r->fade = {true, f.has_fade, f.start_ms, f.end_ms, f.total_ms, f.audio_end_ms, f.depth_lu};
    }
    const uint32_t rate = static_cast<uint32_t>(first.sample_rate);
    if (!sec) sec = static_cast<uint32_t>((samples + rate / 2) / rate);
    r->format = {};
    r->format.present = true;
    r->format.sec = sec;
    r->format.sample_rate = rate;
    r->format.channels = static_cast<uint8_t>(first.channels);
    r->format.kbps = static_cast<uint16_t>(first.bitrate_kbps);
    std::snprintf(r->format.codec, sizeof r->format.codec, "%s", first.codec ? first.codec : "");
    take_tags(path, file, *r);
    static uint8_t env[LOUDNESS_ENV_COLUMNS];
    int columns = 0;
    loudness_envelope(l.get(), env, &columns);
    columns = std::min(columns, REPLAYGAIN_COLUMNS);
    if (columns > 1) {
        r->waveform.present = true;
        r->waveform.sec = sec;
        r->waveform.columns = columns;
        std::memcpy(r->waveform.level, env, static_cast<size_t>(columns));
    }
    /* Another audio track was chosen meanwhile: this is not of that one. */
    if (const auto now = std::make_unique<replaygain_t>(); replaygain_load(path, now.get()) ? now->audio_track.id != track : track != 0) return 1;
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

void Measurer::forget(const std::string& path) {
    {
        std::lock_guard<std::mutex> l(m_);
        found_.erase(path);
        if (at_ == path) stale_ = true;
    }
    cv_.notify_all();
}

bool Measurer::still_wanted(const std::string& path) const {
    std::lock_guard<std::mutex> l(m_);
    return !quit_ && !stale_ && std::find(wanted_.begin(), wanted_.end(), path) != wanted_.end();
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
        at_ = path;
        stale_ = false;
        l.unlock();
        Measured m;
        const auto r = std::make_unique<replaygain_t>();
        bool done = replaygain_load(path.c_str(), r.get()) && r->loudness.present && r->waveform.present && r->format.present;
        if (done) m = of(*r);
        else done = measure(path, m);
        l.lock();
        at_.clear();
        if (!done || stale_) continue;              /* ended: no longer wanted; or forgotten */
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
