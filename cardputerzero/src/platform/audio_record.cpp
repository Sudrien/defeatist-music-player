/* SPDX-License-Identifier: MIT */
#include "audio_record.h"

#include "alsa_ctl.h"
#include "esp_log.h"
#include "flac_file.h"

/* As audio_play.cpp, which has the implementation. */
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "miniaudio.h"
#include "card_names.h"

#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace platform {
namespace {

const char* TAG = "record";
using Clock = std::chrono::steady_clock;

/* src: chosen. How often the ring is emptied, and the inputs looked at; how
 * long an open one may give nothing; how often the file is put on the card. */
constexpr auto kTurn = std::chrono::milliseconds(50);
constexpr auto kPoll = std::chrono::seconds(2);
constexpr auto kStall = std::chrono::milliseconds(1500);
constexpr auto kSync = std::chrono::seconds(10);
constexpr unsigned kRingSeconds = 8, kPeriodMs = 100;
/* src: chosen. Left free: the card is the system's too. */
constexpr uint64_t kReserve = 200ull << 20;

/* The codec's left converter hears the board's microphone on Line 1P and the
 * jack's on Line 2P; its right, nothing. */
constexpr const char* kSwitch = "PGAL Select";
constexpr const char* kBuiltInItem = "Line 1P";
constexpr const char* kJackItem = "Line 2P";

bool is_monitor(const ma_device_info& d) { return lower(id_of(d)).find(".monitor") != std::string::npos; }

/* The kernel's switch for the jack, if there is one: 1 in, 0 out, -1 not
 * known. */
int jack_in() {
    DIR* d = opendir("/dev/input");
    if (!d) return -1;
    int is = -1;
    while (const dirent* e = readdir(d)) {
        if (std::strncmp(e->d_name, "event", 5) != 0) continue;
        const int fd = ::open((std::string("/dev/input/") + e->d_name).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        constexpr int kBits = 8 * sizeof(long);
        unsigned long has[SW_MAX / kBits + 1] = {}, on[SW_MAX / kBits + 1] = {};
        if (ioctl(fd, EVIOCGBIT(EV_SW, sizeof has), has) >= 0 && ioctl(fd, EVIOCGSW(sizeof on), on) >= 0) {
            for (const int bit : {SW_MICROPHONE_INSERT, SW_HEADPHONE_INSERT}) {
                if (is < 0 && (has[bit / kBits] >> (bit % kBits) & 1)) is = on[bit / kBits] >> (bit % kBits) & 1;
            }
        }
        ::close(fd);
    }
    closedir(d);
    return is;
}

uint64_t room(const std::string& path) {
    struct statvfs v{};
    if (statvfs(path.c_str(), &v) != 0) return 0;
    const uint64_t free = uint64_t{v.f_bavail} * v.f_frsize;
    return free > kReserve ? free - kReserve : 0;
}

struct Input {
    std::string key;
    InputKind kind;
    ma_device_info device;      /* nothing in it for Default */
};

} // namespace

struct AudioRecord::Impl {
    ma_context context{};
    ma_device device{};
    bool open_ = false;
    std::string key;            /* what is open */
    InputKind kind = InputKind::None;
    unsigned in_channels = 1, channels = 1, bits = 24;
    uint32_t rate = 0;

    /* One writer, the callback, and one reader. Whole frames as they are kept. */
    std::vector<int32_t> ring;
    size_t size = 0;                        /* in frames */
    std::atomic<uint64_t> put{0}, got{0};   /* frames, ever */
    std::atomic<uint64_t> lost{0}, heard{0};
    std::atomic<bool> keep{false};          /* into the ring */
    std::atomic<uint32_t> peak{0};          /* 0..2^31 */
    std::atomic<uint64_t> nothing{0};       /* frames of exact zero, the latest */

    std::unique_ptr<AlsaEnum> pga;
    std::string pga_was;

    std::mutex wake_mutex;
    std::condition_variable wake;

    static void data_cb(ma_device* d, void*, const void* in, ma_uint32 count) {
        auto* m = static_cast<Impl*>(d->pUserData);
        const auto* x = static_cast<const int32_t*>(in);
        const unsigned ic = m->in_channels, c = m->channels;
        uint32_t top = 0;
        for (ma_uint32 i = 0; i < count; i++) {
            for (unsigned k = 0; k < c; k++) {
                const int64_t v = x[i * ic + k];
                top = std::max(top, static_cast<uint32_t>(v < 0 ? -v : v));
            }
        }
        uint32_t was = m->peak;
        while (top > was && !m->peak.compare_exchange_weak(was, top)) {}
        if (top) m->nothing = 0;
        else m->nothing += count;
        m->heard.fetch_add(count, std::memory_order_relaxed);
        if (!m->keep.load(std::memory_order_acquire)) return;
        const uint64_t at = m->put.load(std::memory_order_relaxed);
        const uint64_t free = m->size - (at - m->got.load(std::memory_order_acquire));
        const ma_uint32 n = static_cast<ma_uint32>(std::min<uint64_t>(count, free));
        const int shift = m->bits == 16 ? 16 : 8;
        for (ma_uint32 i = 0; i < n; i++) {
            int32_t* to = &m->ring[((at + i) % m->size) * c];
            for (unsigned k = 0; k < c; k++) to[k] = x[i * ic + k] >> shift;
        }
        m->put.store(at + n, std::memory_order_release);
        if (n < count) m->lost.fetch_add(count - n, std::memory_order_relaxed);
    }

    void switch_to(const Input& i) {
        if (i.kind != InputKind::BuiltIn && i.kind != InputKind::Jack) return;
        if (!pga) {
            pga = std::make_unique<AlsaEnum>("hw:" + card_of(id_of(i.device)), kSwitch);
            pga_was = pga->get();
        }
        keep_switch(i.kind);
    }

    /* Looked at again all the while: something else moves it when a plug
     * goes in. */
    void keep_switch(InputKind k) {
        if (!pga || (k != InputKind::BuiltIn && k != InputKind::Jack)) return;
        const char* item = k == InputKind::Jack ? kJackItem : kBuiltInItem;
        const std::string now = pga->get();
        if (now.empty() || now == item) return;
        ESP_LOGI(TAG, "%s '%s' from '%s' to '%s'", pga->card().c_str(), kSwitch, now.c_str(), item);
        pga->set(item);
    }

    void restore_switch() {
        if (pga && !pga_was.empty() && pga->get() != pga_was) pga->set(pga_was);
        pga.reset();
    }

    void close() {
        if (open_) {
            ma_device_stop(&device);        /* first: see audio_play.cpp */
            ma_device_uninit(&device);
            open_ = false;
            restore_switch();
        }
        key.clear();
        kind = InputKind::None;
    }

    bool make(const Input& i, unsigned want) {
        ma_device_config c = ma_device_config_init(ma_device_type_capture);
        c.capture.pDeviceID = i.kind == InputKind::Default ? nullptr : &i.device.id;
        c.capture.format = ma_format_s32;
        c.capture.channels = want;
        c.sampleRate = 0;               /* its own */
        /* Long ones: nobody waits for it, and the board is slow. */
        c.periodSizeInMilliseconds = kPeriodMs;
        c.periods = 5;
        c.dataCallback = data_cb;
        c.pUserData = this;
        return ma_device_init(&context, &c, &device) == MA_SUCCESS;
    }

    bool open(const Input& i) {
        const bool codec = i.kind == InputKind::BuiltIn || i.kind == InputKind::Jack;
        switch_to(i);
        bool ok = make(i, codec ? 2 : 0);
        if (ok && device.capture.channels > 2) {        /* no more than a file here has */
            ma_device_uninit(&device);
            ok = make(i, 2);
        }
        if (!ok) {
            restore_switch();
            return false;
        }
        in_channels = device.capture.channels;
        channels = codec ? 1 : in_channels;
        rate = device.sampleRate;
        bits = device.capture.internalFormat == ma_format_s16 || device.capture.internalFormat == ma_format_u8 ? 16 : 24;
        peak = 0;
        nothing = 0;
        heard = 0;
        open_ = true;
        key = i.key;
        kind = i.kind;
        if (ma_device_start(&device) != MA_SUCCESS) {
            close();
            return false;
        }
        return true;
    }
};

AudioRecord::AudioRecord() : impl_(std::make_unique<Impl>()) {
    worker_ = std::thread([this] { run(); });
}

AudioRecord::~AudioRecord() {
    stop_ = true;
    impl_->wake.notify_all();
    worker_.join();
}

void AudioRecord::listen(bool on) {
    if (listen_.exchange(on) != on) impl_->wake.notify_all();
}

void AudioRecord::next_input(int by) {
    if (!busy()) step_ += by;
    impl_->wake.notify_all();
}

void AudioRecord::start() {
    wanted_ = true;
    impl_->wake.notify_all();
}

void AudioRecord::stop() {
    wanted_ = false;
    impl_->wake.notify_all();
}

RecordStatus AudioRecord::status() const {
    std::lock_guard<std::mutex> l(mutex_);
    return status_;
}

RecordEnd AudioRecord::take_end() {
    std::lock_guard<std::mutex> l(mutex_);
    return std::exchange(end_, RecordEnd{});
}

int AudioRecord::take_peak() { return static_cast<int>(std::min<uint32_t>(impl_->peak.exchange(0) >> 16, 32767)); }

void AudioRecord::run() {
    Impl& m = *impl_;
    bool context = false;
    std::vector<Input> inputs;
    std::string chosen, refused, path, folder;
    app::FlacFile file;
    std::vector<int32_t> block;
    auto looked = Clock::time_point{}, moved = Clock::now(), synced = moved;
    uint64_t seen = 0;
    bool known = false, by_hand = false;    /* chosen, by next_input() */
    const char* home = std::getenv("HOME");

    const auto find = [&](const std::string& key) -> const Input* {
        for (const auto& i : inputs) if (i.key == key) return &i;
        return nullptr;
    };
    /* What is in the ring, into the file. */
    const auto empty = [&] {
        const uint64_t end = m.put.load(std::memory_order_acquire);
        uint64_t at = m.got.load(std::memory_order_relaxed);
        bool ok = true;
        while (ok && at < end) {
            const size_t from = at % m.size, n = std::min<uint64_t>(end - at, m.size - from);
            ok = file.write(&m.ring[from * m.channels], static_cast<unsigned>(std::min<size_t>(n, 8192)));
            at += std::min<size_t>(n, 8192);
            m.got.store(at, std::memory_order_release);
        }
        return ok;
    };
    const auto tell = [&](RecordEnd::Why why) {
        std::lock_guard<std::mutex> l(mutex_);
        end_ = {why, path};
    };
    const auto finish = [&](RecordEnd::Why why) {
        m.keep = false;
        /* The callback that may be in the ring still is done with it when
         * the device has stopped. */
        if (m.open_) m.close();
        empty();
        if (!file.close() && why == RecordEnd::Stopped) why = RecordEnd::Failed;
        ESP_LOGI(TAG, "%s: %llu frames, %llu lost", path.c_str(), static_cast<unsigned long long>(file.frames()),
                 static_cast<unsigned long long>(m.lost.load()));
        wanted_ = false;
        recording_ = false;
        tell(why);
    };

    while (!stop_) {
        const auto now = Clock::now();
        const bool active = listen_ || wanted_ || recording_;
        if (!active) {
            if (m.open_) m.close();
            known = false;
            refused.clear();
            std::unique_lock<std::mutex> l(m.wake_mutex);
            m.wake.wait_for(l, std::chrono::milliseconds(500), [&] { return stop_ || listen_ || wanted_; });
            continue;
        }
        if (!context) {
            context = ma_context_init(nullptr, 0, nullptr, &m.context) == MA_SUCCESS;
            if (!context) ESP_LOGE(TAG, "no audio backend");
        }

        /* Not while recording: it can take longer than a moment. */
        if (!recording_ && (!known || now - looked >= kPoll)) {
            looked = now;
            known = true;
            ma_device_info* list = nullptr;
            ma_uint32 count = 0;
            inputs.clear();
            if (!context || ma_context_get_devices(&m.context, nullptr, nullptr, &list, &count) != MA_SUCCESS) count = 0;
            const int jack = jack_in();
            bool codec = false, still = false;
            for (ma_uint32 i = 0; i < count; i++) {
                const ma_device_info& d = list[i];
                if (is_monitor(d) || is_bluetooth(d)) continue;
                if (is_codec(d)) {
                    if (codec) continue;
                    codec = true;
                    inputs.push_back({"built in", InputKind::BuiltIn, d});
                    if (jack != 0) inputs.push_back({"jack", InputKind::Jack, d});
                } else if (is_usb(d)) {
                    const std::string key = "usb:" + card_of(id_of(d));
                    if (key == refused) still = true;
                    else if (!find(key)) inputs.push_back({key, InputKind::Usb, d});
                }
            }
            if (!codec && count) inputs.push_back({"default", InputKind::Default, {}});
            if (!still) refused.clear();
            if (!by_hand || !find(chosen)) {
                by_hand = false;
                chosen.clear();
            }

            /* By itself: what somebody plugged in before what is always
             * there; the jack only if it is known to have a plug in it. */
            if (chosen.empty()) {
                for (const auto& i : inputs) if (chosen.empty() && i.kind == InputKind::Usb) chosen = i.key;
                if (chosen.empty() && jack == 1 && find("jack")) chosen = "jack";
                if (chosen.empty() && !inputs.empty()) chosen = inputs.front().key;
            }
        }
        if (const int by = step_.exchange(0); by && !recording_ && inputs.size() > 1) {
            const int n = static_cast<int>(inputs.size());
            int at = 0;
            while (at < n && inputs[static_cast<size_t>(at)].key != chosen) at++;
            chosen = inputs[static_cast<size_t>(((at + by) % n + n) % n)].key;
            by_hand = true;
        }

        const uint64_t heard = m.heard;
        if (heard != seen || !m.open_) {
            seen = heard;
            moved = now;
        }
        const bool dead = m.open_ && (now - moved > kStall || ma_device_get_state(&m.device) != ma_device_state_started);
        if (dead) {
            ESP_LOGW(TAG, "%s gives nothing", m.key.c_str());
            if (recording_) {
                finish(RecordEnd::Gone);
            } else {
                if (m.kind == InputKind::Usb) refused = m.key;
                m.close();
                if (wanted_.exchange(false)) tell(RecordEnd::NotBegun);
            }
            known = false;
            chosen.clear();
            continue;
        }
        m.keep_switch(m.kind);

        bool failed = false;
        if (!recording_ && (!m.open_ || m.key != chosen)) {
            if (m.open_) m.close();
            if (const Input* i = find(chosen)) {
                if (m.open(*i)) {
                    moved = Clock::now();
                    ESP_LOGI(TAG, "%s \"%s\", %u Hz, %u bits, %u channels", i->key.c_str(), i->device.name, m.rate, m.bits, m.channels);
                } else {
                    ESP_LOGW(TAG, "%s \"%s\" would not open", i->key.c_str(), i->device.name);
                    failed = true;
                    if (i->kind == InputKind::Usb) {
                        refused = i->key;
                        known = false;
                        chosen.clear();
                    }
                }
            }
        }

        /* The first that miniaudio gives is a period of nothing. */
        const bool begun = m.heard >= uint64_t{m.rate} * kPeriodMs * 2 / 1000;
        if (wanted_ && !recording_ && m.open_ && !begun) {
            /* in a moment */
        } else if (wanted_ && !recording_) {
            folder = app::recordings_folder();
            path = folder.empty() ? "" : app::recording_name(folder);
            if (folder.empty() || !m.open_) {
                wanted_ = false;
                tell(RecordEnd::NotBegun);
            } else if (!room(folder)) {
                wanted_ = false;
                tell(RecordEnd::Full);
            } else if (!file.open(path, m.channels, m.bits, m.rate)) {
                wanted_ = false;
                tell(RecordEnd::Failed);
            } else {
                m.size = size_t{m.rate} * kRingSeconds;
                m.ring.assign(m.size * m.channels, 0);
                m.put = m.got = 0;
                m.lost = 0;
                recording_ = true;
                synced = now;
                m.keep.store(true, std::memory_order_release);
                ESP_LOGI(TAG, "to %s", path.c_str());
            }
        } else if (recording_) {
            if (!empty()) {
                finish(room(folder) ? RecordEnd::Failed : RecordEnd::Full);
            } else if (!wanted_) {
                finish(RecordEnd::Stopped);
            } else if (now - synced >= kSync) {
                synced = now;
                if (!room(folder)) finish(RecordEnd::Full);
                else if (!file.sync()) finish(RecordEnd::Failed);
            }
        }

        {
            const uint64_t left = room(folder.empty() ? home ? home : "/tmp" : folder);
            std::lock_guard<std::mutex> l(mutex_);
            status_.looked = true;
            status_.inputs = static_cast<int>(inputs.size());
            const Input* i = find(m.open_ ? m.key : chosen);
            status_.kind = i ? i->kind : InputKind::None;
            status_.name = i ? i->device.name : "";
            status_.open = m.open_;
            status_.failed = failed || (status_.failed && !m.open_ && i);
            status_.recording = recording_;
            status_.silent = m.open_ && m.nothing >= uint64_t{m.rate} * 3 / 10;
            if (m.open_) {
                status_.rate = m.rate;
                status_.channels = m.channels;
                status_.bits = m.bits;
            }
            if (recording_) {
                status_.ms = file.frames() * 1000 / m.rate;
                status_.bytes = file.bytes();
                status_.lost_ms = m.lost * 1000 / m.rate;
            }
            status_.path = path;
            /* As if it did not get any smaller, which FLAC sees to. */
            if (m.open_) status_.room_s = left / (uint64_t{m.rate} * m.channels * (m.bits / 8));
        }
        std::unique_lock<std::mutex> l(m.wake_mutex);
        m.wake.wait_for(l, failed ? std::chrono::milliseconds(1000) : std::chrono::milliseconds(kTurn));
    }
    if (recording_) finish(RecordEnd::Stopped);
    m.close();
    if (context) ma_context_uninit(&m.context);
}

} // namespace platform
