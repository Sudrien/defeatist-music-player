/*
 * audio_play.cpp -- see audio_play.h. The card selection and the watch on
 * /dev/snd are lothesome-audio-analyzer's audio_capture.cpp (MIT), for
 * playback.
 *
 * SPDX-License-Identifier: MIT
 */
#include "audio_play.h"

#include "bluealsa.h"
#include "esp_log.h"

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <vector>

#include <poll.h>
#include <semaphore.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace platform {
namespace {

const char* TAG = "output";
using Clock = std::chrono::steady_clock;

/* src: chosen, as Lothesome's: how often the devices are looked at when
 * nothing says they changed, and how long one may take nothing. */
constexpr auto kPoll = std::chrono::seconds(2);
constexpr auto kStall = std::chrono::milliseconds(1500);
/* src: chosen. Paused or stopped this long, the device is let go: its
 * amplifier off, and free for another program. */
constexpr auto kIdle = std::chrono::seconds(5);

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/* ALSA's id (":1,0", "hw:1,0") or a pulse sink's name: both are the char
 * array at the start of the union. */
const char* id_of(const ma_device_info& d) { return d.id.alsa; }

bool is_codec(const ma_device_info& d) {
    return lower(d.name).find("es8389") != std::string::npos || lower(id_of(d)).find("es8389") != std::string::npos;
}

bool is_bluetooth(const ma_device_info& d) {
    const std::string id = lower(id_of(d));
    return id.find("bluez") != std::string::npos || id.find("bluealsa") != std::string::npos ||
           lower(d.name).find("bluetooth") != std::string::npos;
}

std::string card_of(const char* id) {
    int card = -1;
    if (std::sscanf(id, ":%d", &card) == 1 || std::sscanf(id, "hw:%d", &card) == 1 ||
        std::sscanf(id, "plughw:%d", &card) == 1) {
        return std::to_string(card);
    }
    if (const char* at = std::strstr(id, "CARD=")) {
        const std::string name = at + 5;
        return name.substr(0, name.find(','));
    }
    return id;
}

/* By name, or by the usbid file the kernel gives a USB card. */
bool is_usb(const ma_device_info& d) {
    if (lower(d.name).find("usb") != std::string::npos || lower(id_of(d)).find("usb") != std::string::npos) return true;
    const std::string card = card_of(id_of(d));
    if (card.empty() || card.find('/') != std::string::npos) return false;
    const bool number = card.find_first_not_of("0123456789") == std::string::npos;
    std::error_code ec;
    return std::filesystem::exists("/proc/asound/" + (number ? "card" + card : card) + "/usbid", ec);
}

struct Candidate {
    std::string key;
    OutputKind kind;
    const ma_device_info* device;       /* nullptr: the system's default */
};

} // namespace

const char* output_kind_name(OutputKind k) {
    switch (k) {
    case OutputKind::Default:   return "default";
    case OutputKind::Codec:     return "built in";
    case OutputKind::Usb:       return "USB";
    case OutputKind::Bluetooth: return "Bluetooth";
    case OutputKind::None:      break;
    }
    return "none";
}

struct AudioPlay::Impl {
    engine::PlayerEngine* engine = nullptr;
    ma_context context{};
    ma_context alsa{};                      /* bluez-alsa's, if it is wanted */
    bool alsa_made = false;
    ma_device device{};
    bool open_ = false;
    uint32_t rate = 0;
    uint32_t latency = 0;                   /* frames the device holds, at `rate` */
    std::atomic<uint64_t> frames{0};
    std::atomic<uint32_t> silent{0};        /* frames since the last sound */
    bool told = false;                      /* the callback's: woken for this silence */
    sem_t wake;                             /* a semaphore: the callback may post it */

    Impl() { sem_init(&wake, 0, 0); }
    ~Impl() {
        if (alsa_made) ma_context_uninit(&alsa);
        sem_destroy(&wake);
    }

    static void data_cb(ma_device* device, void* out, const void*, ma_uint32 count) {
        auto* self = static_cast<Impl*>(device->pUserData);
        const size_t n = self->engine->render(static_cast<int32_t*>(out), count, self->rate);
        self->frames.fetch_add(count, std::memory_order_relaxed);
        if (n) {
            self->silent = static_cast<uint32_t>(count - n);
            self->told = false;
            return;
        }
        const uint32_t s = self->silent.load() + count;
        self->silent = std::min(s, uint32_t{1} << 30);
        /* All played out, and a track at another rate is waiting. */
        if (!self->told && s >= self->latency) {
            const uint32_t w = self->engine->wanted_rate();
            if (w && w != self->rate) {
                self->told = true;
                sem_post(&self->wake);
            }
        }
    }

    void close() {
        if (!open_) return;
        /* Stopped first: uninit only joins the thread, and with its card
         * unplugged that thread is in a loop only a stop ends. */
        ma_device_stop(&device);
        ma_device_uninit(&device);
        open_ = false;
    }

    /* A PCM of bluez-alsa's is ALSA's, whatever the rest goes through. */
    ma_context* context_for(const ma_device_info* which) {
        if (!which || std::strncmp(id_of(*which), "bluealsa:", 9) != 0) return &context;
        const ma_backend only = ma_backend_alsa;
        if (!alsa_made) alsa_made = ma_context_init(&only, 1, nullptr, &alsa) == MA_SUCCESS;
        return alsa_made ? &alsa : nullptr;
    }

    bool try_open(const ma_device_info* which, ma_share_mode share) {
        ma_context* from = context_for(which);
        if (!from) return false;
        ma_device_config c = ma_device_config_init(ma_device_type_playback);
        c.playback.pDeviceID = which ? &which->id : nullptr;
        c.playback.format = ma_format_s32;
        c.playback.channels = 2;
        c.playback.shareMode = share;
        c.sampleRate = rate;
        c.performanceProfile = ma_performance_profile_conservative;     /* music: fewer wakes */
        c.dataCallback = data_cb;
        c.pUserData = this;
        c.noPreSilencedOutputBuffer = MA_TRUE;
        c.noClip = MA_TRUE;
        c.alsa.noMMap = from == &alsa;
        return ma_device_init(from, &c, &device) == MA_SUCCESS;
    }

    bool open(const ma_device_info* which, OutputKind kind, uint32_t r, OutputInfo& info) {
        rate = r;
        silent = 0;
        told = false;
        latency = UINT32_MAX;
        info.error.clear();
        /* The card itself, then through the mixer, if something has it. */
        if (!(which && try_open(which, ma_share_mode_exclusive)) && !try_open(which, ma_share_mode_shared)) {
            info.error = "could not open";
            return false;
        }
        const uint64_t held = uint64_t{device.playback.internalPeriodSizeInFrames} * device.playback.internalPeriods;
        latency = static_cast<uint32_t>(held * r / std::max<ma_uint32>(1, device.playback.internalSampleRate));
        if (ma_device_start(&device) != MA_SUCCESS) {
            ma_device_uninit(&device);
            info.error = "could not start";
            return false;
        }
        open_ = true;
        info.kind = kind;
        info.name = which ? which->name : device.playback.name;
        info.rate = r;
        info.device_rate = device.playback.internalSampleRate;
        return true;
    }
};

AudioPlay::AudioPlay(engine::PlayerEngine& engine) : engine_(engine), impl_(std::make_unique<Impl>()) {
    impl_->engine = &engine_;
    engine_.on_wake([this] { sem_post(&impl_->wake); });
    worker_ = std::thread([this] { run(); });
}

AudioPlay::~AudioPlay() {
    engine_.on_wake(nullptr);
    stop_ = true;
    sem_post(&impl_->wake);
    worker_.join();
}

OutputInfo AudioPlay::info() const {
    std::lock_guard<std::mutex> l(mutex_);
    return info_;
}

void AudioPlay::next_output() {
    next_requested_ = true;
    sem_post(&impl_->wake);
}

void AudioPlay::run() {
    Impl& m = *impl_;
    if (ma_context_init(nullptr, 0, nullptr, &m.context) != MA_SUCCESS) {
        ESP_LOGE(TAG, "no audio backend");
        std::lock_guard<std::mutex> l(mutex_);
        info_.error = "no audio backend";
        return;
    }
    ESP_LOGI(TAG, "backend %s", ma_get_backend_name(m.context.backend));
    std::thread watcher([this] { watch_devices(); });

    BlueAlsaWatch bluealsa;
    std::vector<ma_device_info> devices;    /* ours: miniaudio's go at the next look */
    std::vector<Candidate> outputs;
    std::string current, chosen;            /* keys; "" none, and automatic */
    OutputKind current_kind = OutputKind::None;
    std::vector<std::string> refused;       /* not tried again until unplugged */
    auto looked = Clock::time_point{};
    auto progressed = Clock::now(), needed = Clock::now();
    uint64_t seen = 0;

    while (!stop_) {
        const auto now = Clock::now();
        if (devices_changed_.exchange(false) || now - looked >= kPoll) {
            looked = now;
            ma_device_info* list = nullptr;
            ma_uint32 count = 0;
            devices.clear();
            if (ma_context_get_devices(&m.context, &list, &count, nullptr, nullptr) == MA_SUCCESS) {
                devices.assign(list, list + count);
            }
            /* Each that bluez-alsa has, in place of what else there is by
             * Bluetooth: for that device PipeWire has its telephone at best,
             * and ALSA's own list has "bluealsa" for any. */
            std::vector<ma_device_info> theirs;
            for (const auto& address : bluealsa.outputs()) {
                ma_device_info d{};
                std::snprintf(d.id.alsa, sizeof d.id.alsa, "bluealsa:DEV=%s,PROFILE=a2dp", address.c_str());
                std::snprintf(d.name, sizeof d.name, "Bluetooth, %s", address.c_str());
                if (std::find(refused.begin(), refused.end(), std::string(id_of(d))) == refused.end()) {
                    std::string same = address;
                    std::replace(same.begin(), same.end(), ':', '_');
                    devices.erase(std::remove_if(devices.begin(), devices.end(), [&](const auto& x) {
                        const std::string id = id_of(x);
                        return id.rfind("bluealsa", 0) == 0 || (is_bluetooth(x) && id.find(same) != std::string::npos);
                    }), devices.end());
                }
                theirs.push_back(d);
            }
            devices.insert(devices.begin(), theirs.begin(), theirs.end());
            refused.erase(std::remove_if(refused.begin(), refused.end(), [&](const std::string& id) {
                return std::none_of(devices.begin(), devices.end(), [&](const auto& d) { return id == id_of(d); });
            }), refused.end());

            outputs.clear();
            for (const auto& d : devices) {
                if (std::find(refused.begin(), refused.end(), id_of(d)) != refused.end()) continue;
                const OutputKind kind = is_codec(d)       ? OutputKind::Codec
                                        : is_bluetooth(d) ? OutputKind::Bluetooth
                                        : is_usb(d)       ? OutputKind::Usb
                                                          : OutputKind::None;
                if (kind == OutputKind::None) continue;
                const std::string key = std::string(output_kind_name(kind)) + ":" +
                                        (kind == OutputKind::Bluetooth ? id_of(d) : card_of(id_of(d)));
                /* A card is listed several times over; its first is it. */
                if (std::none_of(outputs.begin(), outputs.end(), [&](const auto& c) { return c.key == key; })) {
                    outputs.push_back({key, kind, &d});
                }
            }
            /* The system's default, where there is no codec: a PC. */
            const bool codec = std::any_of(outputs.begin(), outputs.end(),
                                           [](const auto& c) { return c.kind == OutputKind::Codec; });
            if (!codec && !devices.empty()) outputs.push_back({"default", OutputKind::Default, nullptr});
        }

        const auto find = [&](const std::string& key) -> const Candidate* {
            for (const auto& c : outputs) if (c.key == key) return &c;
            return nullptr;
        };
        if (!chosen.empty() && !find(chosen)) chosen.clear();
        if (next_requested_.exchange(false) && outputs.size() > 1) {
            size_t at = 0;
            while (at < outputs.size() && outputs[at].key != current) at++;
            chosen = outputs[at < outputs.size() ? (at + 1) % outputs.size() : 0].key;
        }
        const Candidate* want = chosen.empty() ? nullptr : find(chosen);
        for (const OutputKind k : {OutputKind::Usb, OutputKind::Bluetooth, OutputKind::Codec, OutputKind::Default}) {
            for (const auto& c : outputs) if (!want && c.kind == k) want = &c;
        }

        const uint64_t frames = m.frames;
        if (frames != seen || !m.open_) {
            seen = frames;
            progressed = now;
        }
        const bool dead = m.open_ && (now - progressed > kStall || ma_device_get_state(&m.device) != ma_device_state_started);
        const bool gone = m.open_ && !find(current);
        if (dead || gone) {
            ESP_LOGW(TAG, "%s %s", current.c_str(), gone ? "is gone" : "stopped taking sound");
            m.close();
            if (current_kind == OutputKind::Usb || current_kind == OutputKind::Bluetooth) engine_.set_paused(true);
            if (dead && !gone) {
                /* Still listed and not working: the next best, until it
                 * has been unplugged. The codec and the default are tried
                 * again, there being nothing better. */
                if (const Candidate* c = find(current); c && c->kind != OutputKind::Codec && c->device) {
                    refused.emplace_back(id_of(*c->device));
                }
                devices_changed_ = true;
            }
            current.clear();
            current_kind = OutputKind::None;
            std::lock_guard<std::mutex> l(mutex_);
            info_ = OutputInfo{};
            sem_post(&m.wake);
            continue;
        }

        const bool needs = engine_.wants_output();
        if (needs || m.silent < m.latency) needed = now;
        const uint32_t rate = engine_.wanted_rate();
        const bool rate_due = m.open_ && rate && rate != m.rate && m.silent >= m.latency;

        if (m.open_ && now - needed > kIdle) {
            ESP_LOGI(TAG, "%s let go", current.c_str());
            m.close();
        } else if (want && needs && rate && (!m.open_ || rate_due || want->key != current)) {
            m.close();
            OutputInfo next;
            if (m.open(want->device, want->kind, rate, next)) {
                current = want->key;
                current_kind = want->kind;
                progressed = now;
                ESP_LOGI(TAG, "%s \"%s\", %u Hz%s", current.c_str(), next.name.c_str(), (unsigned)rate,
                         next.device_rate == rate ? "" : " (converted)");
            } else {
                ESP_LOGW(TAG, "%s: %s", want->key.c_str(), next.error.c_str());
                if (chosen == want->key) chosen.clear();
                if (want->device && want->kind != OutputKind::Codec) {
                    refused.emplace_back(id_of(*want->device));
                    devices_changed_ = true;
                }
                current.clear();
                current_kind = OutputKind::None;
            }
            std::lock_guard<std::mutex> l(mutex_);
            info_ = next;
        }
        {
            std::lock_guard<std::mutex> l(mutex_);
            info_.outputs = static_cast<int>(outputs.size());
        }

        /* Until something changes; looked at often only while a device
         * that should be taking sound might have stopped. */
        timespec until{};
        clock_gettime(CLOCK_REALTIME, &until);
        const long ms = devices_changed_ ? 50 : m.open_ ? 250 : 2000;
        until.tv_nsec += (ms % 1000) * 1000000L;
        until.tv_sec += ms / 1000 + until.tv_nsec / 1000000000L;
        until.tv_nsec %= 1000000000L;
        sem_timedwait(&m.wake, &until);
    }
    watcher.join();
    m.close();
    ma_context_uninit(&m.context);
}

/* /dev/snd's nodes come and go a few at a time, and udev gives a new one
 * its group a moment later: a burst is let finish, and a new card given a
 * second, or it would be refused until unplugged. DEFEATIST_SND_DIR is
 * another directory, for tools/unplug-test.sh. */
void AudioPlay::watch_devices() {
    const char* env = std::getenv("DEFEATIST_SND_DIR");
    const char* dir = env && *env ? env : "/dev/snd";
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0 || inotify_add_watch(fd, dir, IN_CREATE | IN_DELETE) < 0) {
        ESP_LOGI(TAG, "%s is not watched", dir);
        if (fd >= 0) ::close(fd);
        return;
    }
    alignas(inotify_event) char buf[4096];
    while (!stop_) {
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 250) <= 0) continue;
        bool created = false;
        do {
            for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) {
                for (char* at = buf; at < buf + n;) {
                    const auto* e = reinterpret_cast<const inotify_event*>(at);
                    created = created || (e->mask & IN_CREATE);
                    at += sizeof(inotify_event) + e->len;
                }
            }
        } while (!stop_ && poll(&p, 1, 100) > 0);
        for (int i = 0; created && i < 10 && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        devices_changed_ = true;
        sem_post(&impl_->wake);
    }
    ::close(fd);
}

} // namespace platform
