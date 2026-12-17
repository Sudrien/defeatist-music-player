/*
 * audio_record.h -- the recorder: a microphone or a line in, to a FLAC file
 * in ~/Music/Recordings.
 *
 * The inputs are a USB sound card's, the jack's microphone and the board's
 * own. The last two are one codec with a switch (PGAL Select), which is put
 * back at the end; what is known of it and of cards going away is
 * lothesome-audio-analyzer's, learnt on a board. Not Bluetooth: a headset's
 * microphone takes its music away. Never a "monitor", what is being played.
 *
 * The input is open only while listen() or a recording asks for it. One
 * thread has the device and the file; the device's callback only copies
 * into a ring, 8 s of it, so a slow card costs nothing until then.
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

namespace platform {

enum class InputKind { None, Default, BuiltIn, Jack, Usb };

struct RecordStatus {
    InputKind kind = InputKind::None;       /* what is open, or would be */
    std::string name;                       /* as ALSA describes it */
    int inputs = 0;
    uint32_t rate = 0, channels = 0, bits = 0;      /* of what is open */
    bool looked = false;                    /* for inputs: nothing is known before */
    bool failed = false;                    /* it would not open */
    bool open = false;
    bool recording = false;
    bool silent = false;                    /* exactly nothing for 300 ms: muted */
    uint64_t ms = 0;                        /* of it, recorded */
    uint64_t bytes = 0;                     /* of the file */
    uint64_t lost_ms = 0;                   /* that the ring had no room for */
    uint64_t room_s = 0;                    /* how much more there is room for, at least */
    std::string path;                       /* the recording, or the last one */
};

/* How one ended, told once. */
struct RecordEnd {
    enum Why { Nothing, Stopped, Full, Gone, Failed, NotBegun } why = Nothing;
    std::string path;
};

class AudioRecord {
public:
    AudioRecord();
    ~AudioRecord();             /* ends a recording, and waits for its file */
    AudioRecord(const AudioRecord&) = delete;
    AudioRecord& operator=(const AudioRecord&) = delete;

    void listen(bool on);       /* the input open, for its level */
    void next_input(int by);    /* not while recording */
    void start();
    void stop();
    /* From start() until the file is whole. */
    bool busy() const { return wanted_ || recording_; }

    RecordStatus status() const;
    RecordEnd take_end();
    /* The loudest since the last call, of either channel, as a sample of 16
     * bits: levelhist.h's unit. */
    int take_peak();

private:
    struct Impl;
    void run();

    std::unique_ptr<Impl> impl_;
    mutable std::mutex mutex_;
    RecordStatus status_;
    RecordEnd end_;
    std::atomic<bool> stop_{false}, listen_{false}, wanted_{false}, recording_{false};
    std::atomic<int> step_{0};
    std::thread worker_;
};

} // namespace platform
