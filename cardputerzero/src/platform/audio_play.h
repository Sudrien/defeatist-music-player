/*
 * audio_play.h -- where the engine's sound goes: a USB sound card if one
 * is plugged in, else a Bluetooth headset, else the board's ES8389 and
 * its speaker or jack, which the board switches between itself. Never by
 * itself to HDMI, which is ALSA's default device there.
 *
 * Lothesome's audio_capture turned round, with what it learnt on a board:
 * /dev/snd is watched so that a card coming or going is acted on at once,
 * a device that takes nothing for 1.5 s is taken for gone, and a device
 * is stopped before it is closed, or an unplugged one never lets go.
 *
 * A USB or Bluetooth output that goes away while playing PAUSES, rather
 * than have the speaker carry on with what was in someone's headphones.
 *
 * The device is opened at the track's own rate, past ALSA's mixer where
 * it can be, and again when a track at another rate comes up -- after the
 * last of the one before has been played.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "player_engine.h"

namespace platform {

enum class OutputKind { None, Default, Codec, Usb, Bluetooth };

struct OutputInfo {
    OutputKind kind = OutputKind::None;
    std::string name;           /* as ALSA describes it */
    uint32_t rate = 0;          /* the engine's, which miniaudio is given */
    uint32_t device_rate = 0;   /* the card's; another if it has not that one */
    std::string error;
    int outputs = 0;            /* how many there are to choose between, */
    int at = 0;                 /* and which of them it is */
};

class AudioPlay {
public:
    explicit AudioPlay(engine::PlayerEngine& engine);
    ~AudioPlay();
    AudioPlay(const AudioPlay&) = delete;
    AudioPlay& operator=(const AudioPlay&) = delete;

    OutputInfo info() const;
    /* The next output, kept until it goes away. Nothing with one. */
    void step_output(int by);

private:
    struct Impl;
    void run();
    void watch_devices();

    engine::PlayerEngine& engine_;
    std::unique_ptr<Impl> impl_;
    mutable std::mutex mutex_;
    OutputInfo info_;
    std::atomic<bool> stop_{false};
    std::atomic<int> steps_{0};
    std::atomic<bool> devices_changed_{true};
    std::thread worker_;
};

const char* output_kind_name(OutputKind k);

} // namespace platform
