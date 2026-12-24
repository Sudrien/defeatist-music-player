/*
 * player_engine.h -- plays the Tab5's playlist through the Tab5's
 * decoder, into a ring that whatever the sound goes to reads from.
 *
 * player.c does this on the Tab5 together with the screen, the radio and
 * the board. This is its file playback alone, with the rules it has:
 *
 *   - Gapless is that nothing happens at a track's end. The next file is
 *     decoded straight after it, and the samples meet in the ring.
 *   - Unless there is a crossfade: then the next file's first seconds are
 *     mixed into the last of the one before, in the ring, as they are
 *     decoded. Not, unless asked, between two of one folder, which is an
 *     album as on the Tab5 (settings.h). Across a change of rate there is
 *     nothing to mix: the one goes down over half of it, and the next
 *     comes up over the other half (player.c, THE RATE-CHANGE DIP).
 *   - The clock follows the file. A track at another rate waits in the
 *     ring until the output has been opened again at that rate.
 *   - What is shown is what is HEARD, not what is being decoded, which
 *     can be a track or more ahead.
 *   - Next moves on whatever the play order is; a first Previous goes to
 *     the start of the track, and another soon after it to the one
 *     before (player.c, 6174).
 *
 * Or one radio station, through the Tab5's netdec.c, in the same ring. It
 * has no length and no place to go back to, so next, previous and seek do
 * nothing to it, and a pause lets go of it: going on is what is on then.
 *
 * One thread decodes. The controls may be called from any other; those
 * that need the decoder are queued for it. playlist.c is one list for the
 * process, so there is one engine.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "decoder.h"
#include "effects.h"
#include "playlist.h"

namespace engine {

enum class PlayState { Stopped, Playing, Paused };
/* A station, while nothing of it is heard. */
enum class LiveState { Heard, Connecting, Buffering, Reconnecting };

/* Of a file with several audio tracks (audiotrack.h). */
struct AudioTracks {
    std::vector<audiotrack_t> list;
    uint32_t now = 0;           /* the one that plays */
    uint32_t chosen = 0;        /* by the listener, for this file; 0: nobody has */
};

struct PlayerStatus {
    PlayState state = PlayState::Stopped;
    std::string path;           /* what is heard; the last one, at the list's end */
    int index = -1;             /* its place in the list when it began */
    int count = 0;
    std::string ahead;          /* another, decoded already behind it */
    uint64_t pos_ms = 0;
    uint32_t len_sec = 0;       /* 0: not known */
    uint32_t rate = 0;
    std::shared_ptr<const AudioTracks> audio;       /* null unless there is a choice */
    std::shared_ptr<const chapters_t> chapters;     /* null unless it has some */
    uint32_t tracks = 0;        /* tracks begun, as heard: moves when one does */
    uint32_t underruns = 0;     /* times the ring ran dry inside a track */
    std::string error;          /* the last file, or station, that would not play */

    bool live = false;          /* a station: path is its URL; also after it failed */
    LiveState live_state = LiveState::Heard;
    std::string station;        /* its own name for itself, or the list's */
    std::string title;          /* what it says is on; empty if it does not */
    int kbps = 0;
};

class PlayerEngine {
public:
    PlayerEngine();
    ~PlayerEngine();
    PlayerEngine(const PlayerEngine&) = delete;
    PlayerEngine& operator=(const PlayerEngine&) = delete;

    /* --- controls --------------------------------------------------- */

    /* A folder from its first track, or a file and its folder from there. */
    /* `at` seconds in, if it is a file and can seek. */
    void open(const std::string& path, uint32_t at = 0);
    /* A list that is no folder's, from one of it. */
    void open_list(std::vector<std::string> paths, int index);
    /* A station, by the name to show until it gives its own. */
    void open_station(const std::string& url, const std::string& name);
    void play_index(int index);
    /* The list changed while it plays. An entry is named by its id
     * (mpdqueue.h), since places move. What is heard carries on, whatever
     * becomes of its entry; Play is the exception. */
    enum class Edit { Add, AddNext, Remove, Move, Play, Clear, Shuffle };
    struct Edited { std::atomic<bool> over{false}; bool ok = false; uint32_t id = 0; };    /* id: an added one's */
    /* `to`: a place, -1 the end; for Play, seconds. What came of it, for
     * who wants to know, is there once it is `over`. */
    std::shared_ptr<Edited> edit(Edit what, uint32_t id = 0, int to = -1, const std::string& path = "");
    /* Whether all that has been asked for above has been done. */
    bool settled() const { return asked_ == answered_; }
    void next();
    void prev();
    void seek(uint32_t sec);
    /* The audio track of `path`, if that is what is heard: its number, or 0
     * for the file's own choice. From the second it is at, and from then on:
     * it is kept in the file's sidecar (replaygain.h). */
    void set_audio_track(const std::string& path, uint32_t id);
    void stop();
    void set_paused(bool paused);
    bool paused() const { return !playing_; }
    void set_order(play_order_t order);
    play_order_t order() const { return order_; }
    /* 0 silence, 100 the file's own samples; half a decibel a step. */
    void set_volume(int percent);
    int volume() const { return volume_; }

    /* ReplayGain: what a file is to be turned up or down by. One that comes
     * while its file is heard is come to gradually. */
    void set_replaygain(bool on) { replaygain_ = on; }
    bool replaygain() const { return replaygain_; }
    void set_track_gain(const std::string& path, float db);

    /* Tone, echo and the like, and the speed, which a station has none of. */
    Effects& effects() { return effects_; }

    /* Seconds of crossfade, 0 to kCrossfadeMax, 0 off; and whether two
     * tracks of one folder have it too. For what is decoded from then. */
    static constexpr int kCrossfadeMax = 12;    /* settings.h SETTINGS_CROSSFADE_MAX */
    void set_crossfade(int sec) { crossfade_ = std::clamp(sec, 0, kCrossfadeMax); }
    int crossfade() const { return crossfade_; }
    void set_crossfade_album(bool on) { crossfade_album_ = on; }
    bool crossfade_album() const { return crossfade_album_; }

    PlayerStatus status() const;
    /* The loudest sample rendered since the last call, 0 to 32768, after
     * ReplayGain and before the volume. */
    int take_peak() { return peak_.exchange(0); }
    /* The same of what is decoded and not yet heard: `n` columns of `ms`
     * each, the next first, to 255 as levelhist.h has them. Returns how
     * many ms of it there are, which may be more than the columns hold. */
    int reserve(uint8_t* out, int n, int ms) const;

    /* --- the output's side ------------------------------------------- */

    /* `frames` of stereo at `rate`, all of them written, silence where
     * there is nothing. Returns how many were sound. Samples are 16-bit
     * at the top of 32, so that volume below 100 keeps what it divides. */
    size_t render(int32_t* out, size_t frames, uint32_t rate);

    /* The rate of what is next to be heard; 0 with nothing queued. */
    uint32_t wanted_rate() const;
    /* Whether there is anything for an output to be open for. */
    bool wants_output() const;
    /* Called when that may have become true, from any thread. */
    void on_wake(std::function<void()> f);

private:
    struct Segment {            /* a run of the ring from one track */
        uint64_t start;         /* ring frames, counted since the start */
        uint32_t rate;
        uint64_t base_ms;       /* where in the track it starts */
        std::string path;
        int index;
        uint32_t len_sec;
        bool begins;            /* a track's start, not a seek in one */
        double gain;            /* ReplayGain's */
        bool mono;
    };
    struct Command {
        enum Kind { Open, Station, Index, Next, Prev, Seek, Stop, List, Audio } kind;
        std::string path;
        int value;
        std::string name = {};
        Edit edit = Edit::Add;
        uint32_t id = 0;
        std::shared_ptr<Edited> edited = {};
        std::vector<std::string> list = {};
    };

    void send(Command c);
    void run();
    void handle(const Command& c);
    bool start(const std::string& path, int index);
    void start_from(const std::string& path, int index);
    void advance();
    void change_list(const Command& c);
    void jump(const std::string& path, int index);
    void jump_to(uint32_t sec, const std::string& path);
    void seek_heard(uint32_t sec, bool again = false);
    decoder_t* open_decoder(const std::string& path);
    void choose_audio(const std::string& path, uint32_t id);
    bool heard(Segment* out, bool* more) const;
    bool locate(const Segment& s);
    void decode_block();
    void queue_block(int n, int ch, uint32_t rate);
    void overlap(uint32_t rate, double gain);
    void match(const Segment& was);
    void dip(const Segment& was, uint32_t rate, int sec);
    void start_station();
    void decode_live();
    void on_comments(const uint8_t* p, size_t n);
    LiveState live_state() const;
    void queue_title(const std::string& t);
    bool push();
    void drop_queued();
    void close_decoder();
    void wake();

    /* The decode thread's. */
    decoder_t* dec_ = nullptr;
    std::string dec_path_;
    int dec_index_ = -1;
    uint64_t dec_base_ms_ = 0;
    bool dec_begins_ = false;
    bool dec_new_ = false;      /* the next block starts a segment */
    uint32_t dec_len_ = 0;
    uint32_t dec_rate_ = 0;
    int fruitless_ = 0;         /* tracks in a row that gave nothing */
    std::vector<int16_t> block_;
    std::vector<int16_t> pend_; /* stereo, waiting for room */
    size_t pend_pos_ = 0;
    int64_t prev_at_us_ = 0;
    std::map<std::string, uint32_t> chosen_;    /* where no sidecar can be written */
    bool live_ = false;         /* a station is being decoded */
    bool parked_ = false;       /* or was, and is paused */
    std::string live_url_, live_name_;

    mutable std::mutex cmd_mutex_;
    std::condition_variable cmd_cv_;
    std::deque<Command> cmds_;
    std::atomic<uint32_t> asked_{0}, answered_{0};
    bool quit_ = false;

    /* The ring and what describes it. Held for copies only. */
    mutable std::mutex ring_mutex_;
    std::vector<int16_t> ring_;
    uint64_t rpos_ = 0, wpos_ = 0;
    std::deque<Segment> segs_;
    bool active_ = false;       /* something is playing or about to */
    bool ended_ = false;        /* nothing follows what is in the ring */
    bool dry_ = false;
    bool filling_ = false;      /* a station's, silent until there is enough */
    bool rebuffer_ = false;     /* not for the first time */
    bool live_shown_ = false;
    std::string station_, title_;
    /* Titles of what is in the ring: each is shown from where it was when
     * it came. */
    std::deque<std::pair<uint64_t, std::string>> titles_;
    std::atomic<int> peak_{0};
    std::vector<uint16_t> blocks_;      /* the peak of each kBlock of the ring */
    std::map<std::string, double> gains_;
    struct Inside {                                 /* what a file has in it */
        std::shared_ptr<const AudioTracks> audio;
        std::shared_ptr<const chapters_t> chapters;
    };
    std::map<std::string, Inside> inside_;          /* of what is in the ring */
    double track_gain_ = 1;     /* what is heard has now */
    uint64_t gain_at_ = UINT64_MAX;     /* the segment it is for */
    uint32_t tracks_ = 0;
    uint32_t underruns_ = 0;
    std::string error_;
    std::string opening_;
    int opening_index_ = -1;
    /* A few ms of what a jump dropped, going down, so that it does not click. */
    std::vector<int32_t> tail_;
    size_t tail_pos_ = 0;
    uint32_t tail_rate_ = 0;
    double fade_ = 1;           /* pause's, and a jump's, 0 to 1 */
    /* A crossfade: the ring frames that push() mixes into rather than
     * writes over, and what the outgoing track's samples are scaled by so
     * that the incoming one's ReplayGain, which render() gives the lot, is
     * theirs. */
    uint64_t mix_from_ = 0, mix_to_ = 0;
    double mix_ratio_ = 1;
    double mix_in_ = 1;         /* the incoming track's level trim */
    /* Or, across a change of rate, nothing to mix: the incoming track
     * comes up from silence over those frames, the outgoing having gone
     * down to it. */
    bool mix_dip_ = false;
    double gain_ = 1;           /* towards the volume */
    Effects effects_;
    varispeed_t turning_{};     /* once the speed has not been 1; until a jump */
    std::vector<int16_t> turned_;
    std::vector<float> wet_;
    std::vector<double> wet_gain_;

    std::atomic<bool> playing_{true};
    std::atomic<play_order_t> order_{PLAY_ORDER_ALL};
    std::atomic<int> volume_{100};
    std::atomic<bool> replaygain_{false};
    std::atomic<int> crossfade_{0};
    std::atomic<bool> crossfade_album_{false};
    std::mutex wake_mutex_;
    std::function<void()> wake_;
    std::thread thread_;
};

} // namespace engine
