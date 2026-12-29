/* SPDX-License-Identifier: MIT */
#include "music_page.h"

#include <algorithm>
#include <cstdio>
#include <unistd.h>
#include <utility>

#include "lvgl.h"
#include "tr.h"

namespace ui {
namespace {

using net::Downloads;
using State = net::MusicSource::State;
using What = net::MusicSource::What;

constexpr size_t kMaxText = 200;

} // namespace

MusicPage::MusicPage() : server_(app::read_music_server()), address_(server_.base), user_(server_.user) {
    levels_.push_back({server_.set() ? Top : Form, ""});
}

void MusicPage::shown() { look_at_card(); }

/* Which of the open album's songs are there. */
void MusicPage::look_at_card() {
    Level& l = levels_.back();
    if (l.kind != Songs) return;
    l.here.clear();
    for (const auto& s : l.answer.songs) l.here.push_back(!s.ext.empty() && access(s.path().c_str(), F_OK) == 0);
}

/* What has been answered since: to the level that is open, or the form. */
void MusicPage::look() {
    const uint32_t before = version_;
    source_.answer(answer_, version_);
    if (version_ == before) return;
    if (checking_) {
        if (answer_.state == State::Asking) return;
        checking_ = false;
        checked_ = answer_.state;
        if (checked_ != State::Here) return;
        server_ = tried_;
        password_.clear();
        login_news_ = true;
        login_kept_ = app::write_music_server(server_);
        if (levels_.back().kind == Form && !typing_) levels_ = {{Top, ""}};
        return;
    }
    if (!asked_ || asked_ != levels_.size()) return;        /* it was left before the answer came */
    levels_.back().answer = answer_;
    look_at_card();
}

bool MusicPage::wanted(const net::Song& s) {
    const auto st = downloads_.look(s.url).state;
    return st == Downloads::State::Waiting || st == Downloads::State::Running;
}

void MusicPage::fetch(const net::Song& s) {
    if (!s.ext.empty()) downloads_.add(s.url, s.folder, s.file, s.ext);
}

std::vector<Row> MusicPage::rows(const engine::PlayerStatus& s) {
    look();
    std::vector<Row> v;
    if (typing_) return v;
    const Level& l = levels_.back();
    switch (l.kind) {
    case Top:
        v.push_back({_("artists"), LV_SYMBOL_RIGHT, false});
        v.push_back({_("newest albums"), LV_SYMBOL_RIGHT, false});
        v.push_back({_("search by name"), LV_SYMBOL_RIGHT, false});
        v.push_back({_("address and user"), LV_SYMBOL_RIGHT, false});
        break;
    case Form:
        v.push_back({_("address"), address_.empty() ? "192.168.1.5:4533" : address_, false});      /* what one is like */
        v.push_back({_("user"), user_, false});
        v.push_back({_("password"), std::string(std::min<size_t>(password_.size(), 12), '*'), false});
        v.push_back({_("check and keep"), checking_                      ? _("checking")
                                          : checked_ == State::Refused  ? _("refused")
                                          : checked_ == State::NotOne   ? _("no music server there")
                                          : checked_ != State::Here     ? _("no answer: is there a network?")
                                                                        : LV_SYMBOL_RIGHT, false});
        break;
    case Artists: case Albums:
        for (const auto& a : l.answer.artists) v.push_back({a.name, LV_SYMBOL_RIGHT, false});
        for (const auto& a : l.answer.albums) v.push_back({a.name, a.year ? std::to_string(a.year) : LV_SYMBOL_RIGHT, false});
        break;
    case Songs: {
        const auto& songs = l.answer.songs;
        if (songs.empty()) break;
        size_t here = 0, coming = 0, missing = 0;
        const bool on = s.state != engine::PlayState::Stopped && !s.live;
        for (size_t i = 0; i < songs.size(); i++) {
            const auto& g = songs[i];
            const bool this_one = on && l.here[i] && s.path == g.path();
            std::string mark = this_one ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_OK;
            if (l.here[i]) {
                here++;
            } else if (g.ext.empty()) {
                mark = LV_SYMBOL_CLOSE;
            } else {
                const auto d = downloads_.look(g.url);
                char time[16];
                std::snprintf(time, sizeof time, "%d:%02d", g.duration / 60, g.duration % 60);
                missing++;
                switch (d.state) {
                case Downloads::State::Waiting: mark = "..."; coming++; break;
                case Downloads::State::Running: mark = d.percent < 0 ? std::string(LV_SYMBOL_DOWNLOAD) : std::to_string(d.percent) + "%"; coming++; break;
                case Downloads::State::Full: case Downloads::State::Failed: mark = LV_SYMBOL_WARNING; break;
                default: mark = g.duration ? time : ""; break;
                }
            }
            v.push_back({g.title, mark, this_one});
        }
        const std::string count = std::to_string(here) + "/" + std::to_string(here + missing);
        v.insert(v.begin(), {coming ? _("stop fetching") : missing ? _("fetch all") : _("play all"), missing ? count : LV_SYMBOL_PLAY, false});
        break;
    }
    }
    return v;
}

std::string MusicPage::empty() const {
    if (typing_) {
        const char* what = field_ == Address  ? _("The server's address, then Enter:")
                         : field_ == User     ? _("The user, then Enter:")
                         : field_ == Password ? _("The password, then Enter:")
                                              : _("An artist or an album, then Enter:");
        return std::string(what) + "\n" + text_ + "_";
    }
    switch (levels_.back().answer.state) {
    case State::Asking:   return _("Asking the music server");
    case State::NoAnswer: return _("No answer. Is there a network?");
    case State::NotOne:   return _("There is no music server at that address.");
    case State::Refused:  return _("The music server refused the user or the password.");
    case State::Gone:     return _("The music server no longer has it.");
    default:              return _("Nothing there.");
    }
}

std::string MusicPage::title() const {
    if (typing_ && field_ == kSearch) return _("search by name");
    return levels_.back().title.empty() ? _("music server") : levels_.back().title;
}

void MusicPage::start_typing(int field) {
    typing_ = true;
    field_ = field;
    text_ = field == Address ? address_ : field == User ? user_ : "";
}

void MusicPage::ask(Level l, What what, const std::string& about) {
    checking_ = false;
    l.answer.state = State::Asking;
    levels_.push_back(std::move(l));
    asked_ = levels_.size();
    source_.ask(what, server_, about);
}

void MusicPage::check() {
    Level& l = levels_.back();
    if (address_.empty() || user_.empty() || password_.empty()) {
        l.row = address_.empty() ? Address : user_.empty() ? User : Password;
        start_typing(l.row);
        return;
    }
    tried_ = app::music_server(address_, user_, password_);
    if (!tried_.set()) {
        checked_ = State::NotOne;
        return;
    }
    checking_ = true;
    asked_ = 0;
    source_.ask(What::Hello, tried_);
}

std::string MusicPage::activate(int row) {
    if (row < 0 || typing_) return "";
    Level& l = levels_.back();
    l.row = row;
    const size_t i = static_cast<size_t>(row);
    switch (l.kind) {
    case Top:
        if (row == ByArtist) ask({Artists, _("artists")}, What::Artists);
        else if (row == Newest) ask({Albums, _("newest albums")}, What::Newest);
        else if (row == BySearch) start_typing(kSearch);
        else if (row == Login) {
            checked_ = State::Here;
            levels_.push_back({Form, ""});
        }
        break;
    case Form:
        if (row == Check) check();
        else start_typing(row);
        break;
    case Artists: case Albums: {
        const size_t n = l.answer.artists.size();
        if (i < n) {
            const net::Artist a = l.answer.artists[i];
            ask({Albums, a.name}, What::AlbumsOf, a.id);
        } else if (i - n < l.answer.albums.size()) {
            const net::Album a = l.answer.albums[i - n];
            ask({Songs, a.name}, What::SongsOf, a.id);
        }
        break;
    }
    case Songs: {
        const auto& songs = l.answer.songs;
        if (songs.empty() || i > songs.size()) break;
        look_at_card();
        if (i) {
            const auto& g = songs[i - 1];
            if (l.here[i - 1]) {
                chosen_.clear();
                return g.path();
            }
            if (g.ext.empty()) break;
            chosen_ = g.url;
            fetch(g);
            break;
        }
        const bool coming = std::any_of(songs.begin(), songs.end(), [&](const net::Song& g) { return wanted(g); });
        bool missing = false;
        for (size_t k = 0; k < songs.size(); k++) {
            if (l.here[k] || songs[k].ext.empty()) continue;
            missing = true;
            if (coming) downloads_.cancel(songs[k].url);
            else fetch(songs[k]);
        }
        chosen_.clear();
        if (missing) break;
        for (size_t k = 0; k < songs.size(); k++) if (l.here[k]) return songs[k].path();
        break;
    }
    }
    return "";
}

int MusicPage::up() {
    if (typing_) {
        typing_ = false;
    } else if (levels_.size() > 1) {
        levels_.pop_back();
        asked_ = 0;
    }
    Level& l = levels_.back();
    if (l.kind == Form) password_.clear();
    look_at_card();
    return l.row;
}

void MusicPage::type(uint32_t key) {
    if (key == LV_KEY_BACKSPACE) {
        if (!text_.empty()) text_.pop_back();
        return;
    }
    if (key != LV_KEY_ENTER) {
        if (key >= ' ' && key < 0x7f && text_.size() < kMaxText && (key != ' ' || (field_ != Address && !text_.empty()))) text_ += static_cast<char>(key);
        return;
    }
    if (field_ != Password) while (!text_.empty() && text_.back() == ' ') text_.pop_back();
    if (text_.empty()) return;
    typing_ = false;
    if (field_ == kSearch) {
        term_ = text_;
        ask({Albums, term_}, What::Search, term_);
        return;
    }
    (field_ == Address ? address_ : field_ == User ? user_ : password_) = text_;
    text_.clear();
    checking_ = false;
    checked_ = State::Here;
    /* On to the next that is wanted, and then to the check. */
    if (user_.empty()) levels_.back().row = User;
    else if (password_.empty()) levels_.back().row = Password;
    else levels_.back().row = Check;
    if (levels_.back().row != Check) start_typing(levels_.back().row);
}

bool MusicPage::stop(int row) {
    const Level& l = levels_.back();
    if (typing_ || l.kind != Songs || row < 1 || row > static_cast<int>(l.answer.songs.size())) return false;
    const auto& g = l.answer.songs[static_cast<size_t>(row) - 1];
    if (downloads_.look(g.url).state == Downloads::State::None) return false;
    downloads_.cancel(g.url);
    if (chosen_ == g.url) chosen_.clear();
    return true;
}

MusicPage::News MusicPage::news() {
    look();
    News n;
    n.login = std::exchange(login_news_, false);
    n.kept = login_kept_;
    Downloads::Item i;
    if (!downloads_.take_ended(i)) return n;
    n.state = i.state;
    n.path = i.path;
    n.folder = i.folder;
    if (i.url == chosen_) {
        chosen_.clear();
        n.chosen = true;
    }
    if (!downloads_.busy()) n.album = i.folder.substr(i.folder.rfind('/') + 1);
    look_at_card();
    return n;
}

} // namespace ui
