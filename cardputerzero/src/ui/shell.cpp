/*
 * shell.cpp -- see shell.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "shell.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/stat.h>

#include "backlight.h"
#include "device_status.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fonts.h"
#include "arrow.h"
#include "cuedir.h"
#include "favorites.h"
#include "linux_input.h"
#include "mpdqueue.h"
#include "screenshot_service.h"
#include "sleeptimer.h"
#include "stations.h"
#include "store_status_assets.h"
#include "style.h"
#include "widgets.h"
#include "tr.h"

namespace ui {
namespace {


/* The rows of Settings. */
enum : int { kVolumeRow, kSleepRow, kOrderRow, kGainRow, kFadeRow, kFadeAlbumRow, kTrackRow, kOutputRow, kBluetoothRow, kBrowserRow, kMpdRow, kHotspotRow, kSpinRow, kLanguageRow };

/* Its place among the choices: 0 is the file's own, then the tracks. */
int audio_at(const engine::AudioTracks& a) {
    for (size_t i = 0; i < a.list.size(); i++) if (a.list[i].id == a.chosen) return static_cast<int>(i) + 1;
    return 0;
}

/* The keys' centres under the screen, in its pixels (the sibling apps'). */
constexpr std::array<int, 6> kKeyX = {54, 109, 162, 213, 266, 310};

/* Files' own folder, of nowhere. */
constexpr const char* kFavorites = "favorites:";
constexpr const char* kMusicServer = "music server:";

constexpr std::array<play_order_t, 6> kOrders = {PLAY_ORDER_ALL, PLAY_ORDER_REPEAT_ALL, PLAY_ORDER_EAT, PLAY_ORDER_SHUFFLE,
                                                 PLAY_ORDER_ONE, PLAY_ORDER_REPEAT_ONE};
int order_at(play_order_t o) { return static_cast<int>(std::find(kOrders.begin(), kOrders.end(), o) - kOrders.begin()) % static_cast<int>(kOrders.size()); }

const char* order_name(play_order_t o) {
    switch (o) {
    case PLAY_ORDER_ONE:        return _("one track");
    case PLAY_ORDER_SHUFFLE:    return _("shuffle");
    case PLAY_ORDER_REPEAT_ONE: return _("repeat the track");
    case PLAY_ORDER_REPEAT_ALL: return _("repeat the folder");
    case PLAY_ORDER_EAT:        return _("each once, then out of the list");
    default:                    return _("the folder once");
    }
}

std::string base(const std::string& path) { return path.substr(path.rfind('/') + 1); }

std::string clock_text(uint64_t sec) {
    char b[32];
    if (sec >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", unsigned(sec / 3600), unsigned(sec / 60 % 60), unsigned(sec % 60));
    else std::snprintf(b, sizeof b, "%u:%02u", unsigned(sec / 60), unsigned(sec % 60));
    return b;
}

std::string sleep_name(int step) {
    const int m = sleeptimer_minutes(step);
    if (!m) return _("off");
    char b[24];
    if (m < 60) std::snprintf(b, sizeof b, _("%d min"), m);
    else std::snprintf(b, sizeof b, _("%d h %02d"), m / 60, m % 60);
    return b;
}

} // namespace

Shell::Shell(engine::PlayerEngine& engine, platform::AudioPlay& output, platform::AudioRecord& record, app::Settings& settings)
    : engine_(engine), output_(output), record_(record), last_track_(settings.track), last_station_(settings.station),
      last_station_name_(settings.station_name), volume_(settings.volume) {
    apply_volume();
    engine_.set_order(static_cast<play_order_t>(settings.order));
    engine_.set_replaygain(settings.replaygain);
    engine_.set_crossfade(settings.crossfade);
    engine_.set_crossfade_album(settings.crossfade_album);

    lv_obj_t* s = lv_screen_active();
    lv_obj_set_style_bg_color(s, lv_color_hex(kBlack), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);

    /* The Store's top line: the title in its gold, then what is connected,
     * the time and the battery on its two tabs. */
    title_ = label(s, 14, kGold);
    lv_obj_set_pos(title_, 5, 0);
    lv_label_set_long_mode(title_, LV_LABEL_LONG_DOT);
    lv_obj_set_height(title_, kTitleHeight);
    for (int i = 0; i < 4; i++) arrows_[static_cast<size_t>(i)] = arrow(s, static_cast<Arrow>(i));
    ethernet_ = lv_image_create(s);
    lv_image_set_src(ethernet_, &cp0_status_ethernet);
    lv_obj_align(ethernet_, LV_ALIGN_TOP_RIGHT, -113, 2);
    wifi_ = box(s, kWidth - 109, 2, 22, 15, kBlack);
    for (int i = 0; i < 4; i++) {
        const int h = 6 + 3 * i;
        bars_[static_cast<size_t>(i)] = box(wifi_, i * 6, 15 - h, 4, h, kBorder);
    }
    const auto tab = [&](const lv_image_dsc_t* art, int x, int w) {
        lv_obj_t* t = box(s, x, 0, w, kTitleHeight, kBlack);
        lv_obj_set_style_bg_image_src(t, art, 0);
        lv_obj_set_style_bg_image_opa(t, 140, 0);
        lv_obj_t* l = lv_label_create(t);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, lv_color_white(), 0);
        lv_label_set_text(l, "--");
        lv_obj_center(l);
        return l;
    };
    time_ = tab(&cp0_status_time_background, kWidth - 81, 40);
    battery_ = tab(&cp0_status_battery_background, kWidth - 37, 36);

    page_ = box(s, 0, kTitleHeight, kWidth, kContentHeight, kBlack);
    list_ = std::make_unique<ListView>(page_, kContentHeight);

    record_page_ = std::make_unique<RecordPage>(page_);
    playback_ = std::make_unique<PlaybackPage>(s);
    playback_->set_spinning(settings.spin);

    lv_obj_t* nav = box(s, 0, kHeight - kNavHeight, kWidth, kNavHeight, kBlack);
    star_ = label(nav, 14, kGold);
    lv_obj_set_pos(star_, 1, 3);
    for (size_t i = 0; i < TabCount; i++) {
        const int half = i == Fx ? 8 : 20;
        words_[i] = label(nav, 12, kDim);
        marks_[i] = box(nav, kKeyX[i] - half, kNavHeight - 3, half * 2, 2, kLit);
        dots_[i] = box(nav, kKeyX[i] - 19, kNavHeight - 3, 38, 2, kBlack);
        for (int x = 0; x < 38; x += 4) box(dots_[i], x, 0, 2, 2, kLit);
    }

    toast_ = label(lv_layer_top(), 14, kText);
    lv_obj_set_style_bg_color(toast_, lv_color_hex(kCard), 0);
    lv_obj_set_style_bg_opa(toast_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(toast_, lv_color_hex(kWarn), 0);
    lv_obj_set_style_border_width(toast_, 1, 0);
    lv_obj_set_style_radius(toast_, 4, 0);
    lv_obj_set_style_pad_hor(toast_, 10, 0);
    lv_obj_set_style_pad_ver(toast_, 5, 0);
    lv_obj_set_style_max_width(toast_, kWidth - 24, 0);
    visible(toast_, false);

    help_ = box(lv_layer_top(), 0, kTitleHeight, kWidth, kHeight - kTitleHeight, kBlack);
    const std::array<const char*, 9> keys = {"F X Z C", "Enter", "Tab  V", "Q", "W  E", "A  S  D", "P  N", "3  K", "Esc"};
    for (size_t i = 0; i < keys.size(); i++) {
        lv_obj_t* k = label(help_, 14, kLit);
        lv_label_set_text(k, keys[i]);
        lv_obj_set_pos(k, 12, static_cast<int>(i) * 33 / 2);
        help_words_[i] = label(help_, 14, kText);
        lv_obj_set_pos(help_words_[i], 92, static_cast<int>(i) * 33 / 2);
    }
    visible(help_, false);
    ask_ = box(lv_layer_top(), 0, kTitleHeight, kWidth, kHeight - kTitleHeight, kBlack);
    ask_words_ = label(ask_, 14, kText);
    lv_obj_set_width(ask_words_, kWidth - 32);
    lv_obj_set_style_text_align(ask_words_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(ask_words_);
    visible(ask_, false);

    /* The Store's render_exit_hint(), to its colours; last, so that it is
     * over the rest. */
    leave_ = box(lv_layer_top(), 0, 0, kWidth, kHeight, kBlack);
    lv_obj_set_style_bg_opa(leave_, LV_OPA_80, 0);
    lv_obj_t* card = box(leave_, 34, 58, 252, 54, 0x18181c);
    lv_obj_set_style_border_color(card, lv_color_hex(0x3c3c40), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    leave_words_ = label(card, 14, 0xffffff);
    lv_obj_set_width(leave_words_, 224);
    lv_label_set_long_mode(leave_words_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(leave_words_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(leave_words_);
    visible(leave_, false);
    set_language(language_of(settings.language));

    for (size_t i = 0; i < settings.fx.size() && i < engine::Effects::Count; i++) engine_.effects().set(static_cast<int>(i), settings.fx[i] - '0');
    remote_.set(settings.remote, settings.remote_port);
    mpd_.set(settings.mpd, settings.mpd_port);
    hotspot_page_.load(settings.hotspot, settings.hotspot_password);
    mpd_.look(true);

    const std::string dir = settings.folder;
    if (dir != kFavorites && dir != kMusicServer && (dir.empty() || !app::read_folder(dir, entries_))) enter_folder("", "");
    else enter_folder(dir, last_track_);
    show(Files);
    refresh_status();
    lv_timer_create([](lv_timer_t* t) { static_cast<Shell*>(lv_timer_get_user_data(t))->tick(); }, 250, this);
    lv_timer_create([](lv_timer_t* t) {
        auto* me = static_cast<Shell*>(lv_timer_get_user_data(t));
        me->look_at_remote();
        if (me->esc_down_ && !me->leaving() && lv_tick_elaps(me->esc_at_) >= kHintMs) visible(me->leave_, true);
        me->playback_->hear(me->engine_);
        me->record_page_->hear(me->record_);
    }, 50, this);
    mpd_timer_ = lv_timer_create([](lv_timer_t* t) { static_cast<Shell*>(lv_timer_get_user_data(t))->look_at_mpd(); }, 250, this);
}

void Shell::apply_volume() { engine_.set_volume(muted_ ? 0 : volume_); }

/* A step of the volume also ends a mute. */
void Shell::step_volume(int by) {
    muted_ = false;
    volume_ = std::clamp(volume_ + by, 0, 100);
    apply_volume();
}

/* The words that are set once; the rest are set as they are shown. */
void Shell::set_language(int language) {
    language_ = language;
    i18n_set_lang(language < 0 ? system_language() : static_cast<i18n_lang_t>(language));
    const std::array<const char*, TabCount> names = {_("files"), _("podcast"), _("radio"), _("record"), _("settings"), "fx"};
    for (size_t i = 0; i < TabCount; i++) {
        lv_label_set_text(words_[i], names[i]);
        lv_obj_align(words_[i], LV_ALIGN_CENTER, kKeyX[i] - kWidth / 2, 0);
    }
    const std::array<const char*, 9> help = {
        _("up, down, left, right"), _("play, open, change"), _("what is playing, and back"), _("play, pause"),
        _("10 s back, 10 s on"), _("mute, quieter, louder"), _("previous, next"),
        _("star what plays; keep a row"), _("out of a folder; held 3s, exit"),
    };
    for (size_t i = 0; i < help.size(); i++) lv_label_set_text(help_words_[i], help[i]);
    lv_label_set_text(leave_words_, _("Hold ESC for 3s to exit."));
}

void Shell::collect(app::Settings& s) const {
    s.volume = volume_;
    s.order = engine_.order();
    s.replaygain = engine_.replaygain();
    s.crossfade = engine_.crossfade();
    s.crossfade_album = engine_.crossfade_album();
    s.spin = playback_->spinning();
    s.language = language_ < 0 ? "" : i18n_lang_code(static_cast<i18n_lang_t>(language_));
    s.folder = folder_;
    s.track = last_track_;
    s.station = last_station_;
    s.station_name = last_station_name_;
    s.fx.clear();
    bool flat = true;
    for (int i = 0; i < engine::Effects::Count; i++) {
        const int v = engine_.effects().get(i);
        flat = flat && v == engine::Effects::kFlat[static_cast<size_t>(i)];
        s.fx += static_cast<char>('0' + v);
    }
    if (flat) s.fx.clear();
    s.remote = remote_.wanted();
    s.remote_port = remote_.wanted_port();
    s.mpd = mpd_.wanted();
    s.mpd_port = mpd_.wanted_port();
    s.hotspot = hotspot_page_.on();
    s.hotspot_password = hotspot_page_.password();
}

/* ------------------------------------------------------------------ */

void Shell::show(Tab t) {
    place_[tab_] = list_->selected();
    tab_ = t;
    switch (t) {
    case Files:
        list_->set_empty(!unreadable_.empty() ? _("This folder cannot be read.") : _("Nothing here to play."));
        break;
    case Podcast: podcast_.shown(); break;
    case Record:  list_->set_empty(""); break;
    default:      break;
    }
    const auto s = engine_.status();
    record_page_->show(t == Record);
    look_at_recorder(s);
    refresh_nav(s);
    list_->set_rows(rows_for(t, s));
    list_->select(place_[t]);
    refresh_page(s);
}

std::vector<Row> Shell::rows_for(Tab t, const engine::PlayerStatus& s) {
    std::vector<Row> v;
    switch (t) {
    case Files:
        if (folder_ == kMusicServer) {
            v = music_.rows(s);
            list_->set_empty(music_.empty());
            break;
        }
        for (const auto& e : entries_) {
            if (!e.device.empty()) {
                v.push_back({e.name, mounting_.valid() ? _("opening") : _("not ready yet"), false});
                continue;
            }
            const bool on = e.folder ? s.state != engine::PlayState::Stopped && s.path.rfind(e.path + "/", 0) == 0
                                     : s.state != engine::PlayState::Stopped && s.path == e.path;
            v.push_back({e.name, e.folder ? LV_SYMBOL_RIGHT : on ? LV_SYMBOL_VOLUME_MAX : "", on,
                         !e.folder && e.path.size() >= e.name.size() &&
                             e.path.compare(e.path.size() - e.name.size(), e.name.size(), e.name) == 0});
        }
        break;
    case Podcast:
        v = podcast_.rows(s);
        list_->set_empty(podcast_.empty());
        break;
    case Radio:
        v = radio_.rows(s);
        list_->set_empty(radio_.empty());
        break;
    case Fx: v = fx_.rows(s.live); break;
    case SettingsTab: {
        if (bluetooth_.inside()) return bluetooth_.rows();
        if (const SettingsPage* p = settings_page()) return p->rows();
        const platform::OutputInfo o = output_.info();
        const char* kind = o.kind == platform::OutputKind::Codec       ? _("built in")
                         : o.kind == platform::OutputKind::Usb       ? _("USB")
                         : o.kind == platform::OutputKind::Bluetooth ? _("Bluetooth")
                         : o.kind == platform::OutputKind::Default   ? _("system default")
                         : !o.error.empty()                          ? _("cannot be opened")
                         : o.outputs                                 ? _("when something plays")
                                                                     : _("none found");
        const auto n = [](bool is) { return Row::between(is, 0, 1); };
        v.push_back({_("Volume"), muted_ ? LV_SYMBOL_MUTE : std::to_string(volume_), false, false, Row::between(muted_ ? 50 : volume_, 0, 100)});
        const int64_t left = sleeptimer_seconds_left(esp_timer_get_time(), sleep_at_us_);
        v.push_back({_("Sleep"), sleep_name(sleep_step_) + (left ? "   " + clock_text(static_cast<uint64_t>(left)) : ""), left > 0, false,
                     Row::between(sleep_step_, 0, SLEEPTIMER_STEPS)});
        v.push_back({_("Play"), order_name(engine_.order()), false, false, Row::between(order_at(engine_.order()), 0, static_cast<int>(kOrders.size()) - 1)});
        v.push_back({same("ReplayGain"), engine_.replaygain() ? _("on") : _("off"), false, false, n(engine_.replaygain())});
        char fade[32];
        std::snprintf(fade, sizeof fade, _("%d s"), engine_.crossfade());
        v.push_back({_("Crossfade"), engine_.crossfade() ? fade : _("off"), false, false,
                     Row::between(engine_.crossfade(), 0, engine::PlayerEngine::kCrossfadeMax)});
        v.push_back({_("Same album"), engine_.crossfade_album() ? _("on") : _("off"), false, false, n(engine_.crossfade_album())});
        if (const auto& a = s.audio) {
            const int n = static_cast<int>(a->list.size()), at = audio_at(*a);
            char b[AUDIOTRACK_LABEL_MAX], of[AUDIOTRACK_LABEL_MAX + 32];
            const auto now = std::find_if(a->list.begin(), a->list.end(), [&](const audiotrack_t& t) { return t.id == a->now; });
            audiotrack_label(a->list.data(), n, static_cast<int>(now - a->list.begin()), b, sizeof b);
            std::snprintf(of, sizeof of, at ? "%s" : _("auto: %s"), b);
            v.push_back({_("Audio track"), of, false, false, Row::between(at, 0, n)});
        } else {
            v.push_back({_("Audio track"), "-", false, false, Row::Plain});
        }
        v.push_back({_("Output"), kind, false, false, Row::between(o.at, 0, o.outputs - 1)});
        v.push_back({_("Bluetooth"), bluetooth_.summary(), false, false, Row::Opens});
        v.push_back({_("Web browser"), browser_.summary(), false, false, Row::Opens});
        v.push_back({same("MPD"), mpd_page_.summary(), false, false, Row::Opens});
        v.push_back({_("Hotspot"), hotspot_page_.summary(), false, false, Row::Opens});
        v.push_back({_("Turning cover"), playback_->spinning() ? _("on") : _("off"), false, false, n(playback_->spinning())});
        v.push_back({_("Language"), language_ < 0 ? _("as the system") : i18n_lang_name(static_cast<i18n_lang_t>(language_)), false, false,
                     Row::between(language_, -1, I18N_LANG_COUNT - 1)});
        v.push_back({_("Version"), DEFEATIST_VERSION, false});
        break;
    }
    default:
        break;
    }
    return v;
}

/* Rows that say something that moves, and the title. */
void Shell::refresh_page(const engine::PlayerStatus& s) {
    if (tab_ == SettingsTab && bluetooth_.inside()) {
        const int at = list_->selected();
        const std::string device = bluetooth_.device_at(at);
        list_->set_rows(rows_for(tab_, s));
        if (const int now = bluetooth_.row_of(device, at); now != at) list_->select(now);
    } else {
        list_->set_rows(rows_for(tab_, s));
    }
    refresh_title();
}

/* The title, and after it which of F X Z C work here: the sibling apps'
 * way of saying it. The title gives way to them. */
void Shell::refresh_title() {
    std::string t = "Defeatist";
    if (tab_ == Files && !folder_.empty()) t = folder_ == kFavorites ? _("favorites") : base(folder_).empty() ? folder_ : base(folder_);
    if (on_server()) t = music_.title();
    if (tab_ == Radio && !radio_.title().empty()) t = radio_.title();
    if (tab_ == Podcast && !podcast_.title().empty()) t = podcast_.title();
    if (tab_ == SettingsTab && bluetooth_.inside()) t = bluetooth_.title();
    if (const SettingsPage* p = settings_page()) t = p->title();
    if (tab_ == Record) t = _("record");
    if (tab_ == Fx) t = fx_.title();
    const bool rows = list_->rows().size() > 1;
    bool left = false, right = false;
    const size_t i = static_cast<size_t>(list_->selected());
    /* A value's are beside it, in the list. */
    if ((tab_ == Files && !folder_.empty() && !typing()) || (inside() && !typing())) left = true;
    if ((tab_ == Files && i < entries_.size() && entries_[i].folder) || (tab_ == Radio && !radio_.inside()) ||
        (tab_ == Podcast && podcast_.opens() && !list_->rows().empty()) || (on_server() && music_.opens() && !list_->rows().empty())) right = true;
    if (tab_ == Record) left = right = record_.status().inputs > 1 && !record_.busy();
    std::array<bool, 4> on = {rows, rows, left, right};
    if (playback_->shown()) {
        const auto s = engine_.status();
        const bool file = s.state != engine::PlayState::Stopped && !s.live;
        on = {true, true, file, file};      /* volume; 10 s */
        t = s.live ? _("radio") : base(s.path.substr(0, s.path.rfind('/') == std::string::npos ? 0 : s.path.rfind('/')));
        if (t.empty()) t = "Defeatist";
    }
    if (!lv_obj_has_flag(help_, LV_OBJ_FLAG_HIDDEN)) on = {};
    constexpr int kGap = 5;
    int wide = 0;
    for (int i = 0; i < 4; i++) if (on[static_cast<size_t>(i)]) wide += arrow_w(static_cast<Arrow>(i)) + kGap;
    lv_point_t size;
    lv_text_get_size(&size, t.c_str(), font(14), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int w = std::min<int>(size.x + 1, 176 - wide - 8);
    if (lv_obj_get_width(title_) != w) lv_obj_set_width(title_, w);
    set_text(title_, t);
    int x = 5 + w + 8;
    for (int i = 0; i < 4; i++) {
        lv_obj_t* o = arrows_[static_cast<size_t>(i)];
        visible(o, on[static_cast<size_t>(i)]);
        if (!on[static_cast<size_t>(i)]) continue;
        lv_obj_set_pos(o, x, (kTitleHeight - arrow_h(static_cast<Arrow>(i))) / 2);
        x += arrow_w(static_cast<Arrow>(i)) + kGap;
    }
}

/* In the lists, a line under the one chosen. On the playback page, dots
 * under where what plays, or is paused, is from; none if nothing does. */
void Shell::refresh_nav(const engine::PlayerStatus& s) {
    const bool home = playback_->shown();
    int at = tab_;
    if (home) {
        at = s.state == engine::PlayState::Stopped                     ? TabCount
           : s.live                                                    ? Radio
           : s.path.rfind(app::podcasts_root() + "/", 0) == 0            ? Podcast : Files;
    }
    const Star now = star(s);
    set_text(star_, now == Star::None ? "" : now == Star::Full ? "★" : "☆");
    lv_obj_set_style_text_color(star_, lv_color_hex(now == Star::Full ? kGold : kDim), 0);
    if (record_.busy()) {       /* in place of the word, wherever one is */
        const std::string t = clock_text(record_.status().ms / 1000);
        set_text(words_[Record], LV_SYMBOL_BULLET " " + t);
        lv_obj_align(words_[Record], LV_ALIGN_CENTER, kKeyX[Record] - kWidth / 2, 0);
    }
    const bool fx = !engine_.effects().flat();      /* gold while any is heard, so that it is not wondered at */
    const int mark = at + (home ? TabCount + 1 : 0) + (record_.busy() ? 100 : 0) + (fx ? 200 : 0);
    if (mark == marked_) return;
    marked_ = mark;
    if (!record_.busy()) {
        set_text(words_[Record], _("record"));
        lv_obj_align(words_[Record], LV_ALIGN_CENTER, kKeyX[Record] - kWidth / 2, 0);
    }
    for (int i = 0; i < TabCount; i++) {
        const auto k = static_cast<size_t>(i);
        lv_obj_set_style_text_color(words_[k], lv_color_hex(i == Record && record_.busy() ? kRed : i == Fx && fx ? kGold : i == at ? kLit : kDim), 0);
        visible(marks_[k], !home && i == at);
        visible(dots_[k], home && i == at);
    }
}

void Shell::refresh_now(const engine::PlayerStatus& s) {
    refresh_nav(s);
    PlaybackPage::Around a;
    a.muted = muted_;
    if (sleep_at_us_) a.sleep = clock_text(static_cast<uint64_t>(sleeptimer_seconds_left(esp_timer_get_time(), sleep_at_us_)));
    a.last = last_station_.empty() ? last_track_ : last_station_name_;
    a.measuring = measuring_;
    playback_->refresh(s, a);
}

/* What is playing, over the tab it was asked for from; and back. */
void Shell::show_playback(bool on) {
    playback_->show(on);
    visible(page_, !on);
    refresh_now(engine_.status());
    refresh_title();
}

void Shell::refresh_status() {
    char b[8];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    std::strftime(b, sizeof b, "%H:%M", &tm);
    set_text(time_, b);
    const platform::DeviceStatus d = platform::read_device_status();
    visible(ethernet_, d.ethernet_connected);
    visible(wifi_, d.wifi_connected);
    constexpr std::array<int, 4> from = {1, 30, 60, 80};
    for (size_t i = 0; i < 4; i++) {
        lv_obj_set_style_bg_color(bars_[i], lv_color_hex(d.wifi_strength_percent >= from[i] ? 0x33cc33 : kBorder), 0);
    }
    battery_percent_ = d.battery_present ? std::clamp<int>(d.battery_percent, 0, 100) : -1;
    charging_ = d.battery_present && d.battery_charging;
    if (d.battery_present) std::snprintf(b, sizeof b, "%d%%", std::clamp<int>(d.battery_percent, 0, 100));
    set_text(battery_, d.battery_present ? b : "--");
    lv_obj_set_style_text_color(battery_, lv_color_hex(d.battery_present && d.battery_charging ? 0xfff2a8 : 0xffffff), 0);
}

/* Bluetooth's question or one from the network, over everything; and what came of what it did. */
bool Shell::asked() {
    const bool was = !lv_obj_has_flag(ask_, LV_OBJ_FLAG_HIDDEN);
    std::string q = bluetooth_.question();
    const bool network = q.empty();
    if (const SettingsPage* p = network ? asking() : nullptr) q = p->question();
    if (!q.empty()) set_text(ask_words_, q);
    if (was != !q.empty()) {
        visible(ask_, !q.empty());
        asked_at_ = lv_tick_get();
        platform::set_text_entry(q.empty() ? typing() : !network && bluetooth_.typing());
    }
    if (const std::string n = bluetooth_.news(); !n.empty()) toast(n, 3500);
    return !q.empty();
}

/* Measured ahead: what is heard, if it has not been; what follows, and what
 * follows that; and a file the cursor has been on for a second. */
void Shell::look_at_levels(const engine::PlayerStatus& s) {
    std::vector<std::string> want;
    const auto add = [&](const std::string& p) {
        if (!p.empty() && std::find(want.begin(), want.end(), p) == want.end()) want.push_back(p);
    };
    if (s.state != engine::PlayState::Stopped && !s.live) {
        add(s.path);
        add(s.ahead);
        char next[1024];
        if (playlist_peek_next_copy(engine_.order(), next, sizeof next)) add(next);
    }
    const size_t i = static_cast<size_t>(list_->selected());
    const std::string on = tab_ == Files && !playback_->shown() && !folder_.empty() && i < entries_.size() &&
                           !entries_[i].folder && entries_[i].device.empty() ? entries_[i].path : "";
    if (on != rested_on_) {
        rested_on_ = on;
        rested_at_ = lv_tick_get();
    } else if (lv_tick_elaps(rested_at_) >= 1000) {
        add(on);
    }

    /* Another audio track of the same file: measured anew. */
    const uint32_t track = s.audio ? s.audio->now : 0;
    if (track && track != heard_track_ && s.path == heard_file_) {
        measurer_.forget(s.path);
        engine_.set_track_gain(s.path, 0);
        if (playback_->path() == s.path) playback_->forget_wave();
        remote_wave_.clear();
    }
    if (track || s.path != heard_file_) {
        heard_file_ = s.path;
        heard_track_ = track;
    }

    app::Measured m;
    for (const auto& p : want) if (measurer_.find(p, m) && m.known) engine_.set_track_gain(p, m.gain_db);
    measuring_ = s.state != engine::PlayState::Stopped && !s.live && !s.path.empty() && !measurer_.find(s.path, m);
    if (!s.live && !playback_->has_wave() && measurer_.find(playback_->path(), m)) playback_->set_wave(m.wave);
    measurer_.want(std::move(want));
}

void Shell::tick() {
    run_sleep();
    const auto s = engine_.status();
    look_at_recorder(s);
    if (s.state != engine::PlayState::Stopped && !s.path.empty()) {
        if (s.live) {
            last_station_ = s.path;
            last_station_name_ = s.station.empty() ? s.path : s.station;
            if (s.live_state == engine::LiveState::Heard) radio_.heard(s.path);
        } else {
            last_track_ = s.path;
            last_station_.clear();
        }
    }
    look_at_podcasts(s);
    look_at_music(s);
    asked();
    look_at_levels(s);
    eat();
    remote_.look();
    show_remote();
    mpd_.look(ticks_ % 4 == 0);
    hotspot_page_.look();
    if (!mpd_taken_) show_mpd();
    if (ticks_ % 4 == 0) look_at_drives();
    refresh_now(s);
    refresh_page(s);
    if (++ticks_ % 20 == 0) refresh_status();
    if (toast_until_ && static_cast<int32_t>(lv_tick_get() - toast_until_) >= 0) {
        toast_until_ = 0;
        visible(toast_, false);
    }
}

void Shell::toast(const std::string& text, int ms) {
    set_text(toast_, text, true);
    lv_obj_align(toast_, LV_ALIGN_CENTER, 0, -8);
    visible(toast_, true);
    toast_until_ = (lv_tick_get() + static_cast<uint32_t>(ms)) | 1;
}

void Shell::help(bool on) {
    visible(help_, on);
    refresh_title();
}

/* ------------------------------------------------------------------ */

/* sleeptimer.h's: the fade ends at the time, then a pause, and the volume
 * back where it was for the next time. */
void Shell::run_sleep() {
    if (!sleep_at_us_) return;
    const int64_t now = esp_timer_get_time();
    if (now >= sleep_at_us_) {
        engine_.set_paused(true);
        apply_volume();
        sleep_at_us_ = 0;
        sleep_step_ = 0;
        return;
    }
    if (!muted_) engine_.set_volume(sleeptimer_volume(now, sleep_at_us_, volume_));
}

/* From now; 0 is off. */
void Shell::set_sleep(int step) {
    sleep_step_ = step;
    sleep_at_us_ = step ? esp_timer_get_time() + int64_t{sleeptimer_minutes(step)} * 60 * 1000000 : 0;
    apply_volume();
}

/* ------------------------------------------------------------------ */

void Shell::look_at_remote() {
    web::Remote::Press p;
    bool any = false;
    while (remote_.take(p)) {
        remote_press(p);
        any = true;
    }
    if (any) show_remote();
}

/* The page's presses do what the keys do, and no more: nothing plays during
 * a recording, which can be ended from there and not begun. */
void Shell::remote_press(const web::Remote::Press& p) {
    using Edit = engine::PlayerEngine::Edit;
    const auto s = engine_.status();
    switch (p.kind) {
    case REMOTE_CMD_PLAY:
        if (s.state != engine::PlayState::Playing) play_pause();
        break;
    case REMOTE_CMD_PAUSE:
        if (record_.busy()) record_.stop();
        else engine_.set_paused(true);
        break;
    case REMOTE_CMD_NEXT: control('n'); break;
    case REMOTE_CMD_PREV: control('p'); break;
    case REMOTE_CMD_STAR: toggle_star(); break;
    case REMOTE_CMD_VOLUME:
        muted_ = false;
        volume_ = std::clamp(p.value, 0, 100);
        apply_volume();
        break;
    case REMOTE_CMD_SEEK:
        if (!s.live && s.len_sec) engine_.seek(static_cast<uint32_t>(uint64_t{s.len_sec} * static_cast<uint64_t>(p.value) / 100));
        break;
    case REMOTE_CMD_OPEN:    play_file(p.path); break;
    case REMOTE_CMD_PLAYDIR: if (!recording()) engine_.open(p.path); break;
    case REMOTE_CMD_ADD:     if (decoder_supports(p.path.c_str())) engine_.edit(Edit::Add, 0, -1, p.path); break;
    case REMOTE_CMD_ADDNEXT: if (decoder_supports(p.path.c_str())) engine_.edit(Edit::AddNext, 0, -1, p.path); break;
    case REMOTE_CMD_QDEL:    engine_.edit(Edit::Remove, static_cast<uint32_t>(p.value)); break;
    case REMOTE_CMD_QMOVE:   engine_.edit(Edit::Move, static_cast<uint32_t>(p.value), p.value2); break;
    case REMOTE_CMD_QPLAY:   if (!recording()) engine_.edit(Edit::Play, static_cast<uint32_t>(p.value)); break;
    case REMOTE_CMD_QCLEAR:  engine_.edit(Edit::Clear); break;
    case REMOTE_CMD_RG:      engine_.set_replaygain(p.value); break;
    case REMOTE_CMD_SLEEP:   set_sleep(p.value); break;
    case REMOTE_CMD_XFADE:   engine_.set_crossfade(p.value); break;
    case REMOTE_CMD_XFALBUM: engine_.set_crossfade_album(p.value); break;
    default: break;             /* hello */
    }
}

void Shell::show_remote() {
    if (remote_.take_key()) {
        podcast_.read_key();
        toast(_("The key works, and is kept"), 2500);
    }
    if (remote_.state() != web::Remote::State::On) return;
    const auto s = engine_.status();
    const bool on = s.state != engine::PlayState::Stopped;
    const Words w = words(s);
    const std::string& file = w.file;

    app::Measured m;
    const bool known = !file.empty() && measurer_.find(file, m) && !m.wave.empty();
    if (file != remote_wave_ || known != remote_wave_known_) {
        remote_wave_ = file;
        remote_wave_known_ = known;
        remote_.publish_wave(known ? m.wave : std::vector<uint8_t>{});
    }

    remote_state_t r{};
    const auto put = [](char* to, size_t n, const std::string& from) { std::snprintf(to, n, "%s", from.c_str()); };
    put(r.title, sizeof r.title, w.title);
    put(r.artist, sizeof r.artist, w.artist);
    put(r.album, sizeof r.album, w.album);
    if (on && s.live) {
    } else if (on) {
        put(r.path, sizeof r.path, web::Remote::shown_path(file));
        r.stats_valid = true;
        r.pos_sec = static_cast<uint32_t>(s.pos_ms / 1000);
        r.len_sec = s.len_sec;
        r.can_seek = s.len_sec > 0;
    }
    r.fav = static_cast<int>(star(s));
    r.playing = s.state == engine::PlayState::Playing;
    r.has_next = on && (s.live || chapters_step(s.chapters.get(), static_cast<uint32_t>(s.pos_ms), 1) >= 0 || !s.ahead.empty() || playlist_has_next(engine_.order() == PLAY_ORDER_ONE || engine_.order() == PLAY_ORDER_REPEAT_ONE
                                                                          ? PLAY_ORDER_ALL : engine_.order()));
    r.volume = volume_;
    r.muted = muted_;
    r.recording = record_.busy();
    r.rec_off = true;                   /* no mark for it: it is not begun there */
    r.batt_pct = battery_percent_;
    r.charging = charging_;
    r.rg = engine_.replaygain();
    r.xfade = engine_.crossfade();
    r.xfalbum = engine_.crossfade_album();
    r.sleep_step = sleep_step_;
    r.sleep_left = static_cast<uint32_t>(sleeptimer_seconds_left(esp_timer_get_time(), sleep_at_us_));
    const app::TrackInfo& info = playback_->info();
    remote_.publish(r, !file.empty() && info.path == file && info.w ? file : "");
    remote_.publish_queue(on && !s.live ? s.index : -1);
}

/* What plays, as the network is told it. */
Shell::Words Shell::words(const engine::PlayerStatus& s) {
    if (s.state == engine::PlayState::Stopped) return {};
    if (s.live) return s.title.empty() ? Words{last_station_name_, "", "", ""} : Words{s.title, last_station_name_, "", ""};
    const app::TrackInfo& info = playback_->info();
    if (info.path == s.path) return {info.title, info.artist, info.album, s.path};
    return {app::info_from_name(s.path).title, "", "", s.path};
}

/* ------------------------------------------------------------------ */

/* Often while an app is connected: it is told of each thing that it asks for
 * when that is done and shown, and asks for the next only then. */
void Shell::look_at_mpd() {
    lv_timer_set_period(mpd_timer_, mpdside_clients() ? 5 : 250);
    if (!mpdside_running()) return;
    static mpdside_ask_t a;
    for (;;) {
        if (!mpd_waits_.empty()) {
            MpdWait& w = mpd_waits_.front();
            if (!std::all_of(w.edits.begin(), w.edits.end(), [](const auto& e) { return e->over.load(); })) return;
            const size_t ok = static_cast<size_t>(std::count_if(w.edits.begin(), w.edits.end(), [](const auto& e) { return e->ok; }));
            if (w.kind == MPDSIDE_LOAD) mpdside_done(w.seq, MPDSIDE_OK, static_cast<uint32_t>(ok));
            else mpdside_done(w.seq, ok ? MPDSIDE_OK : w.kind == MPDSIDE_ADD ? MPDSIDE_FULL : MPDSIDE_GONE, ok ? w.edits[0]->id : 0);
            mpd_waits_.pop_front();
        }
        if (!mpdside_take(&a)) break;
        if (!mpd_taken_) mpd_taken_at_ = lv_tick_get();
        mpd_taken_ = true;
        mpd_ask(a);
    }
    if (mpd_taken_ && (engine_.settled() || lv_tick_elaps(mpd_taken_at_) > 800)) {
        mpd_taken_ = false;
        show_mpd();
    }
}

/* As remote_press(). */
void Shell::mpd_ask(const mpdside_ask_t& a) {
    using Edit = engine::PlayerEngine::Edit;
    const auto wait = [&](std::shared_ptr<engine::PlayerEngine::Edited> e) { mpd_waits_.push_back({a.kind, a.seq, {std::move(e)}}); };
    switch (a.kind) {
    case MPDSIDE_TOGGLE:     play_pause(); break;
    case MPDSIDE_PLAY: {
        const auto s = engine_.status();
        if (s.state == engine::PlayState::Playing || recording()) break;
        playlist_lock();        /* what it has put there, and not the last folder */
        const uint32_t first = mpdq_count() && playlist_index_of(last_track_.c_str()) < 0 ? mpdq_id(0) : 0;
        playlist_unlock();
        if (s.state == engine::PlayState::Stopped && first) engine_.edit(Edit::Play, first);
        else play_pause();
        break;
    }
    case MPDSIDE_PAUSE:      engine_.set_paused(true); break;
    case MPDSIDE_NEXT:       control('n'); break;
    case MPDSIDE_PREV:       control('p'); break;
    case MPDSIDE_SEEK:       engine_.seek(static_cast<uint32_t>(std::max(0, a.value))); break;
    case MPDSIDE_VOLUME:     remote_press({REMOTE_CMD_VOLUME, a.value, 0, ""}); break;
    case MPDSIDE_REPLAYGAIN: engine_.set_replaygain(a.value); break;
    case MPDSIDE_CROSSFADE:  engine_.set_crossfade(a.value); break;
    case MPDSIDE_ORDER:      engine_.set_order(static_cast<play_order_t>(a.value)); break;
    case MPDSIDE_PLAY_ID:    if (!recording()) engine_.edit(Edit::Play, a.id, a.value); break;
    case MPDSIDE_OPEN: {
        station_t s{};
        std::snprintf(s.url, sizeof s.url, "%.511s", a.path);
        std::snprintf(s.name, sizeof s.name, "%.63s", a.name);
        for (const auto& k : app::read_stations()) if (!s.name[0] && !std::strcmp(k.url, s.url)) s = k;
        if (!recording()) engine_.open_station(s.url, s.name);
        break;
    }
    case MPDSIDE_ADD: {
        char audio[1024];
        struct stat st {};
        const bool there = stat(cuedir_file_of(a.path, audio, sizeof audio), &st) == 0;
        if (!there) mpdside_done(a.seq, MPDSIDE_NO_FILE, 0);
        else if (!S_ISREG(st.st_mode) || !decoder_supports(a.path)) mpdside_done(a.seq, MPDSIDE_NOT_TRACK, 0);
        else if (a.value > playlist_count()) mpdside_done(a.seq, MPDSIDE_BAD_POS, 0);
        else wait(engine_.edit(Edit::Add, 0, a.value, a.path));
        break;
    }
    case MPDSIDE_MOVE:
        if (a.value < 0 || a.value >= playlist_count()) mpdside_done(a.seq, MPDSIDE_BAD_POS, 0);
        else wait(engine_.edit(Edit::Move, a.id, a.value));
        break;
    case MPDSIDE_DELETE:     wait(engine_.edit(Edit::Remove, a.id)); break;
    case MPDSIDE_CLEAR:      wait(engine_.edit(Edit::Clear)); break;
    case MPDSIDE_SHUFFLE:    wait(engine_.edit(Edit::Shuffle)); break;
    case MPDSIDE_LOAD: {
        MpdWait w{a.kind, a.seq, {}};
        struct To { Shell* me; MpdWait* w; } to{this, &w};
        const bool is = mpdside_playlist(a.path, [](void* ctx, const char* track) {
            auto* t = static_cast<To*>(ctx);
            t->w->edits.push_back(t->me->engine_.edit(Edit::Add, 0, -1, track));
            return t->w->edits.size() < PLAYLIST_MAX;
        }, &to);
        if (!is) mpdside_done(a.seq, MPDSIDE_GONE, 0);
        else mpd_waits_.push_back(std::move(w));
        break;
    }
    default: break;
    }
}

void Shell::show_mpd() {
    if (const std::string gone = mpd_.take_gone(); !gone.empty()) {     /* and its tracks with it, as MPD does */
        std::vector<uint32_t> ids;
        playlist_lock();
        for (int i = 0; i < mpdq_count(); i++) if (std::string(mpdq_path(i)).rfind(gone + "/", 0) == 0) ids.push_back(mpdq_id(i));
        playlist_unlock();
        for (const uint32_t id : ids) engine_.edit(engine::PlayerEngine::Edit::Remove, id);
    }
    const auto s = engine_.status();
    const bool on = s.state != engine::PlayState::Stopped;
    const Words w = words(s);
    static mpdside_state_t r;
    const auto put = [](char* to, size_t n, const std::string& from) { std::snprintf(to, n, "%s", from.c_str()); };
    put(r.title, sizeof r.title, w.title);
    put(r.artist, sizeof r.artist, w.artist);
    put(r.album, sizeof r.album, w.album);
    put(r.path, sizeof r.path, on ? s.path : "");
    r.station = on && s.live;
    r.playing = s.state == engine::PlayState::Playing;
    r.known = on && !s.live;
    r.can_seek = r.known && s.len_sec > 0;
    r.pos_sec = static_cast<uint32_t>(s.pos_ms / 1000);
    r.len_sec = s.len_sec;
    r.volume = muted_ ? 0 : volume_;
    r.order = engine_.order();
    r.replaygain = engine_.replaygain();
    r.crossfade = engine_.crossfade();
    r.queue_at = on && !s.live ? s.index : -1;
    mpdside_publish(&r);
}

/* ------------------------------------------------------------------ */

/* Both lists are files that others may change: looked at once a second. */
Shell::Star Shell::star(const engine::PlayerStatus& s) {
    const std::string at = s.state == engine::PlayState::Stopped ? "" : s.path;
    if (at == star_of_ && lv_tick_elaps(star_at_) < 1000) return star_is_;
    star_of_ = at;
    star_at_ = lv_tick_get();
    const bool can = !at.empty() && (s.live || app::can_be_favorite(at));
    const bool is = can && (s.live ? app::is_kept(app::read_stations(), at) : app::is_favorite(at));
    return star_is_ = !can ? Star::None : is ? Star::Full : Star::Empty;
}

void Shell::toggle_star() {
    const auto s = engine_.status();
    star_at_ = lv_tick_get() - 1000;
    const Star was = star(s);
    if (was == Star::None) return;
    bool ok;
    if (!s.live) {
        ok = app::set_favorite(s.path, was == Star::Empty);
    } else if (was == Star::Full) {
        ok = app::drop_station(s.path);
    } else {
        station_t st{};
        std::snprintf(st.url, sizeof st.url, "%s", s.path.c_str());
        std::snprintf(st.name, sizeof st.name, "%s", last_station_name_.c_str());
        ok = app::keep_station(st);
    }
    if (!ok) toast(_("It could not be kept"), 1800);
    star_at_ = lv_tick_get() - 1000;
    refresh_nav(s);
    if (tab_ == Files && folder_ == kFavorites) enter_folder(folder_, s.path);
}

/* The favorites after the music, if there are any. */
std::vector<app::Entry> Shell::places() const {
    auto v = app::places();
    const auto after_music = v.begin() + (v.empty() ? 0 : 1);       /* and before the drives, which come and go */
    const auto at = v.insert(after_music, {_("music server"), kMusicServer, true, ""});
    if (!app::read_favorites().empty()) v.insert(at, {_("favorites"), kFavorites, true, ""});
    return v;
}

/* In this order a track leaves the list once it has been heard. Here, and
 * not by the Tab5's playlist.c, which would as soon as the next one is
 * decoded. */
void Shell::eat() {
    if (!engine_.settled()) return;
    const auto s = engine_.status();
    const bool on = s.state != engine::PlayState::Stopped;
    if (on && (s.live || s.index < 0)) return;
    playlist_lock();
    const uint32_t id = on ? mpdq_id(s.index) : 0;
    playlist_unlock();
    const uint32_t was = std::exchange(heard_id_, id);
    if (was && was != id && engine_.order() == PLAY_ORDER_EAT) engine_.edit(engine::PlayerEngine::Edit::Remove, was);
}

SettingsPage* Shell::settings_page() const {
    if (tab_ != SettingsTab) return nullptr;
    return browser_.inside() ? static_cast<SettingsPage*>(&browser_) : mpd_page_.inside() ? static_cast<SettingsPage*>(&mpd_page_)
         : hotspot_page_.inside() ? &hotspot_page_ : nullptr;
}

SettingsPage* Shell::asking() const {
    if (!browser_.question().empty()) return &browser_;
    return mpd_page_.question().empty() ? nullptr : &mpd_page_;
}

/* The input is open while its page is seen, but not while something plays:
 * the board has one clock for both. */
void Shell::look_at_recorder(const engine::PlayerStatus& s) {
    const bool playing = s.state == engine::PlayState::Playing;
    if (playing && record_.busy()) engine_.set_paused(true);       /* whatever began it */
    record_.listen(tab_ == Record && !playback_->shown() && !playing);
    if (tab_ == Record) record_page_->refresh(record_.status(), playing);

    const auto end = record_.take_end();
    switch (end.why) {
    case platform::RecordEnd::Nothing:  return;
    case platform::RecordEnd::Stopped:  toast(_("Saved in Music, Recordings"), 2500); break;
    case platform::RecordEnd::Full:     toast(_("The card is full. What was recorded is kept."), 6000); break;
    case platform::RecordEnd::Gone:     toast(_("The input went away. What was recorded is kept."), 6000); break;
    case platform::RecordEnd::Failed:   toast(_("The recording could not be written"), 6000); break;
    case platform::RecordEnd::NotBegun: toast(_("There is nothing to record from"), 2500); break;
    }
    if (!folder_.empty() && end.path.rfind(folder_ + "/", 0) == 0) {       /* it is in the list that is open */
        const size_t row = static_cast<size_t>(tab_ == Files ? list_->selected() : place_[Files]);
        enter_folder(folder_, row < entries_.size() ? entries_[row].path : "");
    }
}

bool Shell::recording() {
    if (record_.busy()) toast(_("Recording: 7 and Enter end it"), 2000);
    return record_.busy();
}

void Shell::enter_folder(const std::string& dir, const std::string& select) {
    unreadable_.clear();
    if (dir.empty()) {
        entries_ = places();
    } else if (dir == kFavorites) {
        entries_.clear();
        for (const auto& p : app::read_favorites()) entries_.push_back({base(p), p, false, ""});
    } else if (dir == kMusicServer) {
        entries_.clear();
        music_.shown();
    }
    else if (!app::read_folder(dir, entries_)) unreadable_ = dir;
    folder_ = dir;
    int at = 0;
    for (size_t i = 0; i < entries_.size(); i++) if (!select.empty() && entries_[i].path == select) at = static_cast<int>(i);
    place_[Files] = at;
    if (tab_ == Files) {
        list_->set_empty(!unreadable_.empty() ? _("This folder cannot be read.") : _("Nothing here to play."));
        list_->set_rows(rows_for(Files, engine_.status()));
        list_->select(at);
    }
}

/* The list of places is as it is now: a drive is there from when it is
 * plugged in, and opens when it has been mounted, by the system or because
 * it was chosen. */
void Shell::look_at_drives() {
    if (mounting_.valid() && mounting_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const std::string at = mounting_.get();
        if (at.empty()) toast(_("It could not be opened"), 2500);
        else if (tab_ == Files && folder_.empty()) enter_folder(at, "");
    }
    if (!folder_.empty()) return;
    auto now = places();
    const auto same_one = [](const app::Entry& a, const app::Entry& b) { return a.path == b.path && a.device == b.device && a.name == b.name; };
    if (std::equal(now.begin(), now.end(), entries_.begin(), entries_.end(), same_one)) return;
    /* Still on the row it was on, whichever that is now. */
    const size_t row = static_cast<size_t>(tab_ == Files ? list_->selected() : place_[Files]);
    int at = 0;
    for (size_t i = 0; row < entries_.size() && i < now.size(); i++) if (same_one(now[i], entries_[row])) at = static_cast<int>(i);
    entries_ = std::move(now);
    place_[Files] = at;
    if (tab_ != Files) return;
    list_->set_rows(rows_for(Files, engine_.status()));
    list_->select(at);
}

void Shell::up() {
    if (folder_.empty()) return;
    const std::string from = folder_;
    if (from == kFavorites || from == kMusicServer || app::is_place(from)) {
        enter_folder("", from);
    } else {
        const size_t slash = from.rfind('/');
        enter_folder(slash ? from.substr(0, slash) : "/", from);
    }
}

void Shell::play_station(const station_t* s) {
    if (!s || recording()) return;
    const auto now = engine_.status();      /* chosen again, it is looked at and not begun again */
    if (now.state != engine::PlayState::Playing || now.path != s->url) engine_.open_station(s->url, s->name);
    show_playback(true);
}

/* An episode goes on from where it was left. */
void Shell::play_file(const std::string& path) {
    if (!recording()) engine_.open(path, positions_.of(path));
}

/* Enter on a file: played, unless it is what plays, and looked at. */
void Shell::choose_file(const std::string& path) {
    if (recording()) return;
    const auto s = engine_.status();
    if (s.state == engine::PlayState::Stopped || s.path != path) {
        if (tab_ == Files && folder_ == kFavorites) {       /* these are what it goes on with */
            std::vector<std::string> all;
            for (const auto& e : entries_) all.push_back(e.path);
            engine_.open_list(std::move(all), list_->selected());
        } else play_file(path);
    }
    else engine_.set_paused(false);
    show_playback(true);
}

/* The Radio and Podcast tabs' further levels, and the music server's. */
bool Shell::inside() const {
    if (on_server()) return music_.inside();
    return tab_ == Radio ? radio_.inside() : tab_ == Podcast ? podcast_.inside() : tab_ == SettingsTab && (bluetooth_.inside() || settings_page());
}
bool Shell::on_server() const { return tab_ == Files && folder_ == kMusicServer; }
bool Shell::typing() const { return on_server() ? music_.typing() : tab_ == Radio ? radio_.typing() : tab_ == Podcast ? podcast_.typing() : settings_page() && settings_page()->typing(); }

void Shell::look_at_podcasts(const engine::PlayerStatus& s) {
    if (s.state != engine::PlayState::Stopped && !s.live) positions_.note(s.path, s.pos_ms, s.len_sec);
    if (ticks_ % 40 == 0) positions_.save();
    const auto n = podcast_.news();
    if (n.key) {
        toast(_("The key works, and is kept"), 2500);
        if (tab_ == Podcast) {          /* it may have gone on by itself */
            platform::set_text_entry(typing());
            list_->select(0);
            refresh_page(s);
            refresh_title();
        }
    }
    if (n.state == net::Downloads::State::Done) {
        if (!n.play.empty() && s.state == engine::PlayState::Stopped) play_file(n.play);
        else toast(std::string(LV_SYMBOL_DOWNLOAD "  ") + n.name, 2500);
    } else if (n.state == net::Downloads::State::Full) {
        toast(_("There is no room for it"), 3000);
    } else if (n.state == net::Downloads::State::Failed) {
        toast(_("The download failed"), 3000);
    }
}

/* Songs of the music server's, as they come. One of the album that plays
 * joins it, at the end; and if that has run out waiting for it, it is gone
 * on with. */
void Shell::look_at_music(const engine::PlayerStatus& s) {
    if (!engine_.settled()) return;     /* the list is about to be another */
    const auto n = music_.news();
    if (n.login) {
        toast(n.kept ? _("The music server answers, and is kept") : _("It could not be kept"), 2500);
        if (on_server()) list_->select(0);
    }
    if (n.state == net::Downloads::State::Done) {
        const bool stopped = s.state == engine::PlayState::Stopped;
        const auto of_album = [&](const std::string& path) { return path.rfind(n.folder + "/", 0) == 0; };
        if (stopped && (n.chosen || of_album(last_track_))) {
            play_file(n.path);
        } else if (!stopped && !s.live && of_album(s.path)) {
            bool there = false;
            char path[1024];
            for (int i = 0; !there && playlist_path_copy(i, path, sizeof path); i++) there = n.path == path;
            if (!there) engine_.edit(engine::PlayerEngine::Edit::Add, 0, -1, n.path);
        }
        if (!n.album.empty()) toast(std::string(LV_SYMBOL_DOWNLOAD "  ") + n.album, 2500);
    } else if (n.state == net::Downloads::State::Full) {
        toast(_("There is no room for it"), 3000);
    } else if (n.state == net::Downloads::State::Failed) {
        toast(_("The download failed"), 3000);
    }
}

void Shell::page_up() {
    int row = 0;
    if (tab_ == SettingsTab) {
        SettingsPage* p = settings_page();
        row = p ? p->up() : bluetooth_.up();
        if (!inside()) row = p == &browser_ ? kBrowserRow : p == &hotspot_page_ ? kHotspotRow : p ? kMpdRow : kBluetoothRow;
    } else {
        row = on_server() ? music_.up() : tab_ == Radio ? radio_.up() : podcast_.up();
    }
    platform::set_text_entry(false);
    refresh_page(engine_.status());
    list_->select(row);
    refresh_title();
}

void Shell::activate() {
    const int i = list_->selected();
    if (on_server()) {
        const bool was = music_.typing(), top = music_.inside();
        const std::string before = music_.title();
        if (const std::string file = music_.activate(i); !file.empty()) choose_file(file);
        platform::set_text_entry(typing());
        refresh_page(engine_.status());
        if (music_.title() != before || music_.typing() != was || music_.inside() != top) list_->select(music_.row());
        return;
    }
    if (tab_ == Radio || tab_ == Podcast) {
        const std::string before = tab_ == Radio ? radio_.title() : podcast_.title();
        if (tab_ == Radio) play_station(radio_.activate(i));
        else if (const std::string file = podcast_.activate(i); !file.empty()) choose_file(file);
        const bool moved = (tab_ == Radio ? radio_.title() : podcast_.title()) != before;
        platform::set_text_entry(typing());
        refresh_page(engine_.status());
        if (moved) list_->select(tab_ == Podcast ? podcast_.row() : 0);
        return;
    }
    if (tab_ == Files && i < static_cast<int>(entries_.size())) {
        const app::Entry e = entries_[static_cast<size_t>(i)];
        if (!e.device.empty()) {
            if (!mounting_.valid()) mounting_ = std::async(std::launch::async, app::mount_drive, e.device);
        } else if (e.folder) enter_folder(e.path, "");
        else choose_file(e.path);
    } else if (tab_ == Record) {
        if (record_.busy()) {
            record_.stop();
        } else {
            engine_.set_paused(true);
            record_.start();
        }
    } else if (tab_ == Fx) {
        fx_.flat(i);
        refresh_page(engine_.status());
    } else if (tab_ == SettingsTab) {
        change(1, true);
    }
}

/* Left and right, on a page whose rows have values. */
void Shell::change(int by, bool round) {
    const int i = list_->selected();
    if (bluetooth_.inside()) {
        const int row = bluetooth_.activate(i);
        refresh_page(engine_.status());
        if (row >= 0) list_->select(row);
        refresh_title();
        return;
    }
    if (SettingsPage* p = settings_page()) {
        if (const std::string say = p->activate(i); !say.empty()) toast(say, 3000);
        platform::set_text_entry(typing());
        refresh_page(engine_.status());
        if (typing()) list_->select(0);
        return;
    }
    /* Enter goes round, left and right to the end. */
    const auto to = [by, round](int at, int n) { return round ? (at + by + n) % n : std::clamp(at + by, 0, n - 1); };
    if (i == kVolumeRow) {
        step_volume(by * 5);
    } else if (i == kSleepRow) {        /* from now */
        if (const int step = to(sleep_step_, SLEEPTIMER_STEPS + 1); step != sleep_step_) set_sleep(step);
    } else if (i == kOrderRow) {
        engine_.set_order(kOrders[static_cast<size_t>(to(order_at(engine_.order()), static_cast<int>(kOrders.size())))]);
    } else if (i == kGainRow) {
        engine_.set_replaygain(to(engine_.replaygain(), 2));
    } else if (i == kFadeRow) {
        engine_.set_crossfade(to(engine_.crossfade(), engine::PlayerEngine::kCrossfadeMax + 1));
    } else if (i == kFadeAlbumRow) {
        engine_.set_crossfade_album(to(engine_.crossfade_album(), 2));
    } else if (i == kTrackRow) {        /* of what plays; kept with that file */
        const auto s = engine_.status();
        if (!s.audio) toast(_("What plays has no other audio track."), 1800);
        else if (const int at = to(audio_at(*s.audio), static_cast<int>(s.audio->list.size()) + 1); at != audio_at(*s.audio))
            engine_.set_audio_track(s.path, at ? s.audio->list[static_cast<size_t>(at - 1)].id : 0);
    } else if (i == kOutputRow) {
        const platform::OutputInfo o = output_.info();
        if (o.outputs > 1) output_.step_output(to(o.at, o.outputs) - o.at);
        else toast(_("There is no other output."), 1800);
    } else if (i == kBluetoothRow) {
        bluetooth_.open();
        refresh_page(engine_.status());
        list_->select(0);
        refresh_title();
    } else if (i == kBrowserRow || i == kMpdRow || i == kHotspotRow) {
        if (i == kMpdRow) mpd_page_.open();
        else if (i == kHotspotRow) hotspot_page_.open();
        else browser_.open();
        refresh_page(engine_.status());
        list_->select(0);
        refresh_title();
    } else if (i == kSpinRow) {
        playback_->set_spinning(to(playback_->spinning(), 2));
    } else if (i == kLanguageRow) {        /* from -1 */
        if (const int l = to(language_ + 1, I18N_LANG_COUNT + 1) - 1; l != language_) set_language(l);
    }
}

void Shell::play_pause() {
    if (recording()) return;
    const auto s = engine_.status();
    if (s.state != engine::PlayState::Stopped) engine_.set_paused(!engine_.paused());
    else if (!last_station_.empty()) engine_.open_station(last_station_, last_station_name_);
    else if (!last_track_.empty()) {
        /* In the list as it is, if it is in it: it may have been changed. */
        playlist_lock();
        const int at = playlist_index_of(last_track_.c_str());
        const uint32_t id = at < 0 ? 0 : mpdq_id(at);
        playlist_unlock();
        if (id) engine_.edit(engine::PlayerEngine::Edit::Play, id, static_cast<int>(positions_.of(last_track_)));
        else play_file(last_track_);
    }
}

bool Shell::leaving() const { return !lv_obj_has_flag(leave_, LV_OBJ_FLAG_HIDDEN); }

/* Esc does what it does when it is let go, so that holding it to exit does
 * not first go back, or say no to what is asked. Held for long enough to be
 * told of the exit and then let go, it does nothing. */
void Shell::released(uint32_t k) {
    if (k != LV_KEY_ESC || !esc_down_) return;
    esc_down_ = false;
    if (quit_) return;
    if (leaving()) visible(leave_, false);
    else if (!esc_closed_) esc();
}

void Shell::esc() {
    if (asked()) {
        if (bluetooth_.question().empty()) {
            SettingsPage* p = asking();
            if (p && lv_tick_elaps(asked_at_) >= 1000) p->answer(false);
        } else {
            bluetooth_.key(LV_KEY_ESC);
        }
        asked();
    } else if (!lv_obj_has_flag(help_, LV_OBJ_FLAG_HIDDEN)) {
        help(false);
    } else if (playback_->shown()) {
        show_playback(false);
    } else if (inside()) {
        page_up();
    } else if (tab_ == Files && !folder_.empty()) {
        up();
    } else if (engine_.status().state != engine::PlayState::Stopped) {
        show_playback(true);
    } else {
        visible(leave_, true);      /* nowhere else to go */
    }
}

/* The player's own keys, the same on every page. */
void Shell::control(uint32_t k) {
    const auto status = engine_.status();
    const uint32_t sec = static_cast<uint32_t>(status.pos_ms / 1000);
    switch (k) {
    case 'q': case ' ': play_pause(); break;
    case 'n': case 'p':
        if (recording()) break;
        if (status.live) {
            play_station(radio_.step(last_station_, k == 'n' ? 1 : -1));
            if (typing()) show_playback(false);     /* a media key, over what is being typed */
        } else if (const int to = chapters_step(status.chapters.get(), static_cast<uint32_t>(status.pos_ms), k == 'n' ? 1 : -1); to >= 0)
            engine_.seek(static_cast<uint32_t>(to));
        else if (k == 'n') engine_.next();
        else engine_.prev();
        break;
    case 'w': engine_.seek(sec > 10 ? sec - 10 : 0); break;
    case 'e': engine_.seek(sec + 10); break;
    case 'a':
        muted_ = !muted_;
        apply_volume();
        toast(muted_ ? std::string(LV_SYMBOL_MUTE) : std::string(LV_SYMBOL_VOLUME_MAX "  ") + std::to_string(volume_), 1000);
        break;
    case 's': case 'd':
        step_volume(k == 'd' ? 5 : -5);
        toast(std::string(LV_SYMBOL_VOLUME_MAX "  ") + std::to_string(volume_), 1000);
        break;
    default: break;
    }
}

void Shell::key(uint32_t k, bool held) {
    if (k >= 'A' && k <= 'Z' && !typing()) k += 'a' - 'A';
    if (held) {
        if (k == LV_KEY_ESC && esc_down_) quit_ = true;
        return;
    }
    if (k & platform::kMediaKey) {      /* whatever is shown, or typed */
        control(k & ~platform::kMediaKey);
        return;
    }
    const bool told = leaving();        /* any key closes it, and does no more */
    if (told) visible(leave_, false);
    if (k == LV_KEY_ESC) {
        esc_down_ = true;
        esc_closed_ = told;
        esc_at_ = lv_tick_get();
        return;
    }
    esc_down_ = false;                  /* that is not told of, if another key is pressed on it */
    if (told) return;
    if (asked()) {
        /* Not by an Enter that was meant for what was there before. */
        if (bluetooth_.question().empty()) {
            SettingsPage* p = asking();
            if (p && lv_tick_elaps(asked_at_) >= 1000 && k == LV_KEY_ENTER) p->answer(true);
        }
        else bluetooth_.key(k);
        asked();
        return;
    }
    if (!lv_obj_has_flag(help_, LV_OBJ_FLAG_HIDDEN)) {      /* any key closes it */
        help(false);
        return;
    }
    if (typing() && k < 0x80) {
        if (on_server()) music_.type(k);
        else if (tab_ == Radio) radio_.type(k);
        else if (tab_ == Podcast) podcast_.type(k);
        else if (const std::string say = settings_page()->type(k); !say.empty()) toast(say, 2500);
        platform::set_text_entry(typing());
        refresh_page(engine_.status());
        if (!typing()) list_->select(on_server() ? music_.row() : tab_ == Podcast ? podcast_.row() : settings_page() ? settings_page()->row() : 0);
        return;
    }
    if (k == '3') {
        toggle_star();
        return;
    }
    if (k == '9') {
        if (tab_ == Fx) {
            show(before_fx_);
            show_playback(playback_before_fx_);
        } else {
            before_fx_ = tab_;
            playback_before_fx_ = playback_->shown();
            if (playback_before_fx_) show_playback(false);
            show(Fx);
        }
        platform::set_text_entry(typing());
        return;
    }
    if (playback_->shown()) {
        switch (k) {
        case LV_KEY_BACKSPACE: case LV_KEY_NEXT: case 'v': show_playback(false); return;
        case LV_KEY_ENTER: k = 'q'; break;
        case 'z': case LV_KEY_LEFT: k = 'w'; break;
        case 'c': case LV_KEY_RIGHT: k = 'e'; break;
        case 'f': case 'x': case LV_KEY_UP: case LV_KEY_DOWN:
            /* These go on while held; the volume at a walk. */
            if (lv_tick_elaps(stepped_at_) < 150) return;
            stepped_at_ = lv_tick_get();
            k = k == 'f' || k == LV_KEY_UP ? 'd' : 's';
            break;
        case '4': case '5': case '6': case '7': case '8': show_playback(false); break;
        case 'k': case 'l': case 'm': case LV_KEY_DEL: return;
        default: break;
        }
    } else if (k == LV_KEY_NEXT || k == 'v') {
        show_playback(true);
        return;
    }
    const auto status = engine_.status();
    switch (k) {
    case '4': case '5': case '6': case '7': case '8':
        show(static_cast<Tab>(k - '4'));
        platform::set_text_entry(typing());
        break;
    case 'f': case LV_KEY_UP:    list_->move(-1); refresh_title(); break;
    case 'x': case LV_KEY_DOWN:  list_->move(1); refresh_title(); break;
    case 'z': case LV_KEY_LEFT:
        if (inside()) page_up();
        else if (tab_ == Files) up();
        else if (tab_ == Record) record_.next_input(-1);
        else if (tab_ == Fx) fx_.change(list_->selected(), -1, status.live), refresh_page(status);
        else if (tab_ == SettingsTab && list_->selected() != kBluetoothRow && list_->selected() != kBrowserRow && list_->selected() != kMpdRow) change(-1);
        break;
    case 'c': case LV_KEY_RIGHT: {
        const size_t i = static_cast<size_t>(list_->selected());
        if (tab_ == SettingsTab) change(1);
        else if (tab_ == Record) record_.next_input(1);
        else if (tab_ == Fx) fx_.change(list_->selected(), 1, status.live), refresh_page(status);
        else if (tab_ == Files && i < entries_.size() && entries_[i].folder) activate();
        else if ((tab_ == Radio && !radio_.inside()) || (tab_ == Podcast && podcast_.opens()) || (on_server() && music_.opens())) activate();
        break;
    }
    case LV_KEY_ENTER:     activate(); break;
    case LV_KEY_BACKSPACE:
        if (inside()) page_up();
        else if (tab_ == Files) up();
        break;
    case LV_KEY_DEL: {
        std::string path;
        if (on_server() && music_.stop(list_->selected())) {
            toast(_("Stopped"), 1000);
            refresh_page(engine_.status());
        }
        if (tab_ != Podcast) break;
        switch (podcast_.remove(list_->selected(), path)) {
        case PodcastPage::Remove::Ask:     toast(_("Again, to delete it"), 3000); break;
        case PodcastPage::Remove::Stopped: toast(_("Stopped"), 1000); break;
        case PodcastPage::Remove::Removed:
            if (status.path == path) engine_.stop();
            toast(_("Deleted"), 1000);
            break;
        default: break;
        }
        refresh_page(engine_.status());
        break;
    }
    case 'l': list_->move(-list_->page()); refresh_title(); break;
    case 'm': list_->move(list_->page()); refresh_title(); break;
    case 'k':
        if (tab_ == Files && folder_ == kFavorites) {
            const size_t i = static_cast<size_t>(list_->selected());
            if (i < entries_.size() && app::set_favorite(entries_[i].path, false)) {
                star_of_.clear();
                toast(_("No longer kept"), 1000);
                enter_folder(folder_, i + 1 < entries_.size() ? entries_[i + 1].path : "");
            }
            break;
        }
        if (tab_ == Podcast) {
            switch (podcast_.toggle_keep(list_->selected())) {
            case PodcastPage::Keep::Kept:    toast(_("Kept"), 1000); break;
            case PodcastPage::Keep::Dropped: toast(_("No longer kept"), 1000); break;
            case PodcastPage::Keep::Failed:  toast(_("It could not be kept"), 1800); break;
            default: break;
            }
            refresh_page(status);
        }
        if (tab_ != Radio) break;
        switch (radio_.toggle_keep(list_->selected())) {
        case RadioPage::Keep::Kept:    toast(_("Kept"), 1000); break;
        case RadioPage::Keep::Dropped: toast(_("No longer kept"), 1000); break;
        case RadioPage::Keep::Failed:  toast(_("It could not be kept"), 1800); break;
        default: break;
        }
        refresh_page(status);
        break;
    case 'q': case ' ': case 'n': case 'p': case 'w': case 'e': case 'a': case 's': case 'd': control(k); break;
    case 'h': case platform::kKeyHelp: help(true); break;
    /* The launcher's, which lets go of them while an app runs. */
    case platform::kKeyBrightnessDown: case platform::kKeyBrightnessUp: {
        std::string error;
        const int p = platform::step_brightness(platform::backlight_directory(), k == platform::kKeyBrightnessUp ? 1 : -1, error);
        if (p < 0) ESP_LOGW("ui", "brightness: %s", error.c_str());
        toast(p < 0 ? std::string(_("The brightness cannot be changed")) : std::string(LV_SYMBOL_IMAGE "  ") + std::to_string(p) + "%", 1200);
        break;
    }
    case platform::kKeyPrintScreen: {
        const auto r = platform::screenshot::capture_active_screen();
        toast(r.success ? _("Screenshot saved") : _("The screenshot could not be saved"), 1800);
        break;
    }
    default: break;
    }
}

} // namespace ui
