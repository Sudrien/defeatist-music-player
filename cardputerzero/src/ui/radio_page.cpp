/* SPDX-License-Identifier: MIT */
#include "radio_page.h"

#include <algorithm>
#include <array>

#include "lvgl.h"
#include "stations.h"
#include "tr.h"

namespace ui {
namespace {

enum MenuRow { Own, Search, Voted, Listened, FirstTag };

/* RADIOBROWSER_TAGS, in its order, as they are shown. */
constexpr std::array<const char*, RADIOBROWSER_TAG_COUNT> kTagNames = {
    N_("pop"), N_("rock"), N_("classical"), N_("jazz"), N_("news"), N_("talk"),
    N_("dance"), N_("electronic"), N_("country"), N_("oldies"), N_("metal"), N_("ambient"),
};
constexpr std::array<const char*, RADIOBROWSER_TAG_COUNT> kTags = RADIOBROWSER_TAGS;

std::string menu_name(int row) {
    switch (row) {
    case Own:      return _("kept stations");
    case Search:   return _("search by name");
    case Voted:    return _("most voted");
    case Listened: return _("most listened");
    default:       return _(kTagNames[static_cast<size_t>(row - FirstTag)]);
    }
}

} // namespace

std::vector<Row> RadioPage::rows(const engine::PlayerStatus& s) {
    std::vector<Row> v;
    if (level_ == Menu) {
        for (int i = 0; i < FirstTag + RADIOBROWSER_TAG_COUNT; i++) v.push_back({menu_name(i), LV_SYMBOL_RIGHT, false});
    } else if (level_ == List) {
        if (!own_) state_ = directory_.answer(list_, version_);
        for (const auto& st : list_) {
            const bool on = s.live && s.state != engine::PlayState::Stopped && s.path == st.url;
            /* In the kept ones, what is said is which no longer is. */
            const bool kept = app::is_kept(kept_, st.url);
            v.push_back({st.name, on ? LV_SYMBOL_VOLUME_MAX : own_ ? (kept ? "" : LV_SYMBOL_CLOSE) : kept ? LV_SYMBOL_OK : "", on});
        }
    }
    return v;
}

std::string RadioPage::empty() const {
    if (level_ == Typing) return std::string(_("A station's name, then Enter:")) + "\n" + term_ + "_";
    if (own_) return _("None yet. K keeps a station from the lists.");
    switch (state_) {
    case net::Directory::State::Asking:   return _("Asking radio-browser.info");
    case net::Directory::State::NoAnswer: return _("radio-browser.info does not answer. Is there a network?");
    default:                              return _("It knows no such station.");
    }
}

std::string RadioPage::title() const {
    if (level_ == Menu) return "";
    return level_ == List && menu_row_ == Search ? term_ : menu_name(menu_row_);
}

void RadioPage::open_list(int row) {
    level_ = List;
    list_.clear();
    kept_ = app::read_stations();
    own_ = row == Own;
    if (own_) {
        list_ = kept_;
        return;
    }
    state_ = net::Directory::State::Asking;
    if (row == Search) directory_.ask(RADIOBROWSER_SEARCH, term_);
    else if (row == Voted) directory_.ask(RADIOBROWSER_TOPVOTE, "");
    else if (row == Listened) directory_.ask(RADIOBROWSER_TOPCLICK, "");
    else directory_.ask(RADIOBROWSER_BYTAG, kTags[static_cast<size_t>(row - FirstTag)]);
}

const station_t* RadioPage::activate(int row) {
    if (level_ == Menu) {
        menu_row_ = row;
        if (row == Search) {
            level_ = Typing;
            term_.clear();
        } else {
            open_list(row);
        }
        return nullptr;
    }
    if (level_ != List || row < 0 || row >= static_cast<int>(list_.size())) return nullptr;
    from_ = list_;
    playing_ = list_[static_cast<size_t>(row)];
    told_ = false;
    return &playing_;
}

int RadioPage::up() {
    level_ = Menu;
    return menu_row_;
}

void RadioPage::type(uint32_t key) {
    if (key == LV_KEY_ENTER) {
        while (!term_.empty() && term_.back() == ' ') term_.pop_back();
        if (!term_.empty()) open_list(Search);
    } else if (key == LV_KEY_BACKSPACE) {
        if (!term_.empty()) term_.pop_back();
    } else if (key >= ' ' && key < 0x7f && term_.size() < 30 && (key != ' ' || !term_.empty())) {
        term_ += static_cast<char>(key);
    }
}

RadioPage::Keep RadioPage::toggle_keep(int row) {
    if (level_ != List || row < 0 || row >= static_cast<int>(list_.size())) return Keep::NoStation;
    const station_t& s = list_[static_cast<size_t>(row)];
    const bool was = app::is_kept(kept_, s.url);
    const bool ok = was ? app::drop_station(s.url) : app::keep_station(s);
    kept_ = app::read_stations();
    return !ok ? Keep::Failed : was ? Keep::Dropped : Keep::Kept;
}

const station_t* RadioPage::step(const std::string& url, int by) {
    const auto at = [&] { return std::find_if(from_.begin(), from_.end(), [&](const station_t& s) { return url == s.url; }); };
    if (at() == from_.end()) from_ = app::read_stations();      /* the last run's station */
    const auto i = at();
    const long n = static_cast<long>(from_.size());
    if (i == from_.end() || n < 2) return nullptr;
    playing_ = from_[static_cast<size_t>((i - from_.begin() + by + n) % n)];
    told_ = false;
    return &playing_;
}

void RadioPage::heard(const std::string& url) {
    if (told_ || url != playing_.url) return;
    told_ = true;
    directory_.count_play(playing_.uuid);
}

} // namespace ui
