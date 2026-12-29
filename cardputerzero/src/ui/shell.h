/*
 * shell.h -- the screen: the title and status line, a page, what is
 * playing, and a word over each of keys 3 to 9.
 *
 *     3 star    4 files   5 podcast   6 radio   7 record   8 settings   9 fx
 *
 * 3 is no page: what plays gets a star, or no longer -- a station is kept, a
 * file is among the favorites. 9 is the speed and effects, and again, back.
 * The others are the same on every page; 7's word is red, and the time, while
 * it records. Nothing plays then. Keys:
 *
 *     F X Z C, or Fn and an arrow    up, down, left, right on a page: those
 *                                    that do something are after its title
 *     Enter                          play, open, change; start and
 *                                    end a recording
 *     Q, Space                       play, pause       As the keyboard has
 *     W  E                           10 s back and on  them in red, with Fn
 *     A  S  D                        mute, volume      or without
 *     L  M                           a page of rows up, down
 *     P  N                           the start of the track, and again
 *                                    soon, the one before; next
 *     K                              on a station, podcast or favorite: keep it,
 *                                    or no longer
 *     Fn and Del                     on an episode: stop its download, or
 *                                    delete it, if pressed twice; on a music
 *                                    server's song: stop its download
 *     Esc, Backspace                 out of a folder; Esc from the top of a list
 *                                    to what is playing; held 3 s on any page, exits,
 *                                    and says so after half a second
 *     Fn and U, Fn and I             the screen dimmer, brighter
 *     H, Help                        these
 *
 * A USB headset's or keyboard's media keys do the same on any page.
 *
 * While a name or an address is typed, every letter and digit is one.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <future>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "audio_play.h"
#include "audio_record.h"
#include "bluetooth_page.h"
#include "hotspot.h"
#include "hotspot_page.h"
#include "browser_page.h"
#include "folder.h"
#include "fx_page.h"
#include "list_view.h"
#include "lvgl.h"
#include "measure.h"
#include "mpd_page.h"
#include "music_page.h"
#include "playback_page.h"
#include "player_engine.h"
#include "podcast_page.h"
#include "radio_page.h"
#include "record_page.h"
#include "remote.h"
#include "settings.h"

namespace ui {

class Shell {
public:
    Shell(engine::PlayerEngine& engine, platform::AudioPlay& output, platform::AudioRecord& record, app::Settings& settings);

    /* A key pressed, or (`held`) still down after 3 s. Esc acts when it is
     * released. */
    void key(uint32_t k, bool held);
    void released(uint32_t k);
    bool quitting() const { return quit_; }
    /* What is kept, as it is now. */
    void collect(app::Settings& s) const;

private:
    enum Tab { Files, Podcast, Radio, Record, SettingsTab, Fx, TabCount };

    void show(Tab t);
    void tick();                /* four times a second */
    void refresh_status();
    void set_language(int language);
    void apply_volume();
    void step_volume(int by);
    void control(uint32_t k);
    void refresh_title();
    void show_playback(bool on);
    void refresh_nav(const engine::PlayerStatus& s);
    void refresh_now(const engine::PlayerStatus& s);
    void refresh_page(const engine::PlayerStatus& s);
    void toast(const std::string& text, int ms);
    void help(bool on);

    void enter_folder(const std::string& dir, const std::string& select);
    void up();
    void look_at_drives();
    void page_up();
    void play_file(const std::string& path);
    void choose_file(const std::string& path);
    bool inside() const;
    bool on_server() const;     /* the Files page is at the music server */
    bool typing() const;
    void look_at_levels(const engine::PlayerStatus& s);
    void look_at_podcasts(const engine::PlayerStatus& s);
    void look_at_music(const engine::PlayerStatus& s);
    void play_station(const station_t* s);
    void activate();
    void change(int by, bool round = false);
    bool asked();
    void play_pause();
    void run_sleep();
    void set_sleep(int step);
    void look_at_remote();      /* what a browser pressed */
    void remote_press(const web::Remote::Press& p);
    void show_remote();         /* and what it is shown */
    void look_at_mpd();         /* the same of MPD's */
    void mpd_ask(const mpdside_ask_t& a);
    void show_mpd();
    /* 3: what plays, kept or among the favorites, or no longer. */
    enum class Star { None, Empty, Full };
    Star star(const engine::PlayerStatus& s);
    void toggle_star();
    std::vector<app::Entry> places() const;     /* the favorites with them */
    void eat();                 /* PLAY_ORDER_EAT's */
    SettingsPage* settings_page() const;    /* the one that is open, or null */
    SettingsPage* asking() const;           /* the one with a question */
    struct Words { std::string title, artist, album, file; };
    Words words(const engine::PlayerStatus& s);     /* for both */
    void look_at_recorder(const engine::PlayerStatus& s);
    bool recording();           /* and says that nothing plays meanwhile */
    std::vector<Row> rows_for(Tab t, const engine::PlayerStatus& s);

    engine::PlayerEngine& engine_;
    platform::AudioPlay& output_;
    platform::AudioRecord& record_;

    Tab tab_ = Files;
    Tab before_fx_ = Files;                 /* where 9 goes back to, */
    bool playback_before_fx_ = false;
    FxPage fx_{engine_.effects()};
    lv_obj_t* star_;                        /* 3's */
    lv_obj_t *title_, *time_, *battery_, *ethernet_, *wifi_;
    std::array<lv_obj_t*, 4> bars_{};
    std::array<lv_obj_t*, 4> arrows_{};     /* up, down, left, right */
    lv_obj_t* page_;
    std::unique_ptr<ListView> list_;
    std::array<int, TabCount> place_{};     /* the row each tab was on */
    std::unique_ptr<PlaybackPage> playback_;
    std::unique_ptr<RecordPage> record_page_;
    uint32_t stepped_at_ = 0;
    app::Measurer measurer_;
    bool measuring_ = false;                /* what is heard */
    std::string heard_file_;                /* what plays, */
    uint32_t heard_track_ = 0;              /* and which of its audio tracks, if it has several */
    std::string rested_on_;                 /* the file under the cursor */
    uint32_t rested_at_ = 0;
    std::array<lv_obj_t*, TabCount> words_{}, marks_{}, dots_{};
    int marked_ = -1;
    lv_obj_t *toast_, *help_, *ask_, *ask_words_;
    std::array<lv_obj_t*, 9> help_words_{};
    int language_ = -1;         /* i18n_lang_t; -1: as the system */
    uint32_t toast_until_ = 0;
    uint32_t asked_at_ = 0;
    uint32_t ticks_ = 0;

    std::string folder_;                    /* "" : the places */
    std::vector<app::Entry> entries_;
    std::string unreadable_;
    std::future<std::string> mounting_;     /* a drive chosen before it was mounted */
    std::string last_track_;
    RadioPage radio_;
    PodcastPage podcast_;
    MusicPage music_;
    BluetoothPage bluetooth_;
    web::Remote remote_{podcast_.downloads()};
    mutable BrowserPage browser_{remote_};
    mpd::Server mpd_;
    mutable MpdPage mpd_page_{mpd_};
    platform::Hotspot hotspot_;
    mutable HotspotPage hotspot_page_{hotspot_};
    struct MpdWait { mpdside_kind_t kind; uint32_t seq; std::vector<std::shared_ptr<engine::PlayerEngine::Edited>> edits; };
    std::deque<MpdWait> mpd_waits_;         /* changes of the list, under way */
    bool mpd_taken_ = false;                /* something is done that is not shown yet, */
    uint32_t mpd_taken_at_ = 0;             /* since */
    lv_timer_t* mpd_timer_;
    uint32_t heard_id_ = 0;
    std::string remote_wave_;               /* whose it was sent last, */
    bool remote_wave_known_ = false;        /* and whether it was one */
    std::string star_of_;                   /* what plays, and its star, */
    Star star_is_ = Star::None;
    uint32_t star_at_ = 0;                  /* looked at then */
    app::Positions positions_;
    std::string last_station_, last_station_name_;  /* played after last_track_, or "" */

    int64_t sleep_at_us_ = 0;               /* 0: off */
    int sleep_step_ = 0;
    bool muted_ = false;
    int battery_percent_ = -1;
    bool charging_ = false;
    int volume_ = 60;                       /* the listener's, through the fade too */

    lv_obj_t *leave_, *leave_words_;        /* "Hold ESC for 3s to exit." */
    static constexpr uint32_t kHintMs = 500;        /* src: the launcher's */
    bool esc_down_ = false, esc_closed_ = false;    /* closed_: by this very press */
    uint32_t esc_at_ = 0;
    bool leaving() const;
    void esc();
    bool quit_ = false;
};

} // namespace ui
