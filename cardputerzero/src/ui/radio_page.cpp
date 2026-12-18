/* SPDX-License-Identifier: MIT */
#include "radio_page.h"

#include <algorithm>
#include <array>

#include "lvgl.h"
#include "stations.h"
#include "tr.h"

namespace ui {
namespace {

enum MenuRow { Own, Search, Address, Voted, Listened, FirstTag };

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
    case Address:  return _("add by address");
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

namespace {

/* The end of what is typed, if all of it would not fit: an address is
 * up to 511 bytes, and its end is the part being typed. */
std::string shown(const std::string& s) {
    constexpr size_t kShown = 120;
    return s.size() > kShown ? "..." + s.substr(s.size() - kShown) : s;
}

} // namespace

std::string RadioPage::empty() const {
    if (level_ == Typing && field_ == Url) {
        std::string say = _("A stream's address, then Enter:");
        if (!said_.empty()) say = said_ + "\n" + say;
        return say + "\n" + shown(text_) + "_";
    }
    if (level_ == Typing && field_ == Name) {
        std::string say = _("Its name, then Enter. With none, the address's host:");
        if (!said_.empty()) say = said_ + "\n" + say;
        return say + "\n" + text_ + "_";
    }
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
    if (level_ == Typing && field_ != Term) return _("add by address");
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
            field_ = Term;
            term_.clear();
        } else if (row == Address) {
            level_ = Typing;
            field_ = Url;
            text_.clear();
            said_.clear();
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
    if (field_ != Term) {
        type_entry(key);
        return;
    }
    if (key == LV_KEY_ENTER) {
        while (!term_.empty() && term_.back() == ' ') term_.pop_back();
        if (!term_.empty()) open_list(Search);
    } else if (key == LV_KEY_BACKSPACE) {
        if (!term_.empty()) term_.pop_back();
    } else if (key >= ' ' && key < 0x7f && term_.size() < 30 && (key != ' ' || !term_.empty())) {
        term_ += static_cast<char>(key);
    }
}

/*
 * A station by hand: its address, then a name, and it is kept, as K keeps
 * one from a list -- into stations.m3u, which the Tab5 reads too. The
 * Tab5 has this as a form on its Wi-Fi portal, from before it had a
 * keyboard on its screen; here the keyboard is there.
 */
void RadioPage::type_entry(uint32_t key) {
    const size_t most = (field_ == Url ? STATION_URL_MAX : STATION_NAME_MAX) - 1;
    if (key == LV_KEY_BACKSPACE) {
        if (!text_.empty()) text_.pop_back();
        return;
    }
    if (key != LV_KEY_ENTER) {
        /* An address has no spaces; a name has none at its start. */
        const bool space = key == ' ';
        if (key >= ' ' && key < 0x7f && text_.size() < most && !(space && (field_ == Url || text_.empty()))) {
            text_ += static_cast<char>(key);
        }
        return;
    }
    while (!text_.empty() && text_.back() == ' ') text_.pop_back();
    if (field_ == Url) {
        if (text_.empty()) return;
        std::string url = text_.find("://") == std::string::npos ? "https://" + text_ : text_;
        if (url.size() >= STATION_URL_MAX || !station_url_writable(url.c_str())) {
            said_ = _("Only an http:// or https:// address.");
            return;
        }
        url_ = url;
        said_.clear();
        field_ = Name;
        text_.clear();
        return;
    }
    station_t s{};
    station_copy(s.name, sizeof s.name, text_.c_str());
    station_copy(s.url, sizeof s.url, url_.c_str());
    if (!station_name_ok(s.name)) s.name[0] = '\0';      /* the host, as for a pasted line */
    if (!app::keep_station(s)) {                         /* not written, or full */
        said_ = _("It could not be kept");
        return;
    }
    said_.clear();
    field_ = Term;
    menu_row_ = Own;
    open_list(Own);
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
