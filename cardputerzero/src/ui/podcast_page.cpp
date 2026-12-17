/* SPDX-License-Identifier: MIT */
#include "podcast_page.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "lvgl.h"
#include "podparse.h"
#include "tr.h"

namespace ui {
namespace {

using net::Downloads;
using State = net::PodSource::State;

constexpr uint32_t kAskMs = 3000;       /* src: chosen */
constexpr size_t kMaxText = 200;

std::string length_text(int sec) {
    if (sec <= 0) return "";
    char b[32];
    const int min = std::max(1, (sec + 30) / 60);
    if (min < 60) std::snprintf(b, sizeof b, _("%d min"), min);
    else std::snprintf(b, sizeof b, _("%d h %02d"), min / 60, min % 60);
    return b;
}

} // namespace

PodcastPage::PodcastPage() : key_(app::read_index_key()), key_works_(!key_.key.empty()) { read_top(); }

void PodcastPage::read_top() { top_ = kept_ = app::read_shows(); }

void PodcastPage::shown() {
    if (level_ == Top) read_top();
    if (level_ == Episodes) merge();
}

bool PodcastPage::kept(const app::Show& s) const {
    return std::any_of(kept_.begin(), kept_.end(), [&](const app::Show& k) { return k.is(s); });
}

/* The feed's episodes, and then what is on the card and not among them. */
void PodcastPage::merge() {
    auto files = app::read_episodes(show_);
    items_.clear();
    for (const auto& e : answer_.episodes) {
        const auto f = files.find(e.file);
        items_.push_back({e.title, e.url, e.file, f == files.end() ? "" : f->second, e.duration});
        if (f != files.end()) files.erase(f);
    }
    for (auto f = files.rbegin(); f != files.rend(); ++f) items_.push_back({f->first, "", f->first, f->second, 0});
}

void PodcastPage::read_key() {
    key_ = app::read_index_key();
    key_works_ = !key_.key.empty();
}

/* What has been answered since. */
void PodcastPage::look() {
    const uint32_t before = version_;
    source_.answer(answer_, version_);
    if (version_ == before) return;
    if (checking_) {
        if (answer_.state == State::Asking) return;
        checking_ = false;
        checked_ = answer_.state;
        if (checked_ != State::Here) return;
        key_works_ = key_news_ = true;
        app::write_index_key(key_);
        if (level_ != Form) return;
        /* On with what it was wanted for. The question was the list of the
         * most listened, so that is here. */
        level_ = Top;
        read_top();
        if (action_ == Search) start_typing(Term);
        else if (action_ == Popular) level_ = Found;
    }
    if (level_ == Found) {
        found_ = answer_.shows;
    } else if (level_ == Episodes) {
        if (show_.title.empty()) show_.title = answer_.show.title;
        merge();
    }
    if (answer_.state == State::Refused) key_works_ = false;
}

std::vector<Row> PodcastPage::rows(const engine::PlayerStatus& s) {
    look();
    std::vector<Row> v;
    const bool on = s.state != engine::PlayState::Stopped;
    if (level_ == Top) {
        for (const auto& p : top_) {
            v.push_back({p.title, kept(p) ? LV_SYMBOL_RIGHT : LV_SYMBOL_CLOSE, on && s.path.rfind(app::show_folder(p) + "/", 0) == 0});
        }
        v.push_back({_("search by name"), LV_SYMBOL_RIGHT, false});
        v.push_back({_("most listened"), LV_SYMBOL_RIGHT, false});
        v.push_back({_("add by address"), LV_SYMBOL_RIGHT, false});
        if (!key_works_) v.push_back({_("Podcast Index key"), LV_SYMBOL_RIGHT, false});
    } else if (level_ == Form) {
        const auto brief = [](const std::string& t) { return t.size() <= 20 ? t : t.substr(0, 10) + "..." + t.substr(t.size() - 4); };
        v.push_back({_("key"), key_.key.empty() ? "api.podcastindex.org" : brief(key_.key), false});      /* where to get one */
        v.push_back({_("secret"), brief(key_.secret), false});
        v.push_back({_("check and keep"), checking_                      ? _("checking")
                                          : checked_ == State::Refused  ? _("refused: is the clock right?")
                                          : checked_ == State::NoAnswer ? _("no answer: is there a network?")
                                                                        : LV_SYMBOL_RIGHT, false});
    } else if (level_ == Found) {
        for (const auto& p : found_) v.push_back({p.title, kept(p) ? LV_SYMBOL_OK : LV_SYMBOL_RIGHT, false});
    } else if (level_ == Episodes) {
        for (const auto& i : items_) {
            const bool this_one = on && !i.path.empty() && s.path == i.path;
            std::string mark = this_one ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_OK;
            if (i.path.empty()) {
                const auto d = downloads_.look(i.url);
                switch (d.state) {
                case Downloads::State::Waiting: mark = "..."; break;
                case Downloads::State::Running: mark = d.percent < 0 ? std::string(LV_SYMBOL_DOWNLOAD) : std::to_string(d.percent) + "%"; break;
                case Downloads::State::Full: case Downloads::State::Failed: mark = LV_SYMBOL_WARNING; break;
                default: mark = length_text(i.duration); break;
                }
            }
            v.push_back({i.title, mark, this_one, true});
        }
    }
    return v;
}

std::string PodcastPage::empty() const {
    if (level_ == Typing) {
        const char* what = field_ == Term    ? _("A podcast's name, then Enter:")
                         : field_ == Address ? _("The address of its feed, then Enter:")
                         : field_ == Key     ? _("Podcast Index asks for a key, free at api.podcastindex.org. The key, then Enter:")
                                             : _("And its secret, then Enter:");
        return std::string(what) + "\n" + text_ + "_";
    }
    switch (answer_.state) {
    case State::Asking:   return level_ == Episodes && !show_.id ? _("Asking for its feed") : _("Asking Podcast Index");
    case State::NoAnswer: return _("No answer. Is there a network?");
    case State::NotAFeed: return _("That address is not a podcast's feed.");
    case State::Refused:  return _("Podcast Index refused the key. Is the clock right?");
    default:              return level_ == Episodes ? _("It has no episodes.") : _("It knows no such podcast.");
    }
}

std::string PodcastPage::title() const {
    switch (level_) {
    case Found:    return action_ == Search ? term_ : _("most listened");
    case Episodes: return show_.title;
    case Form:     return "Podcast Index";
    case Typing:   return field_ == Term ? _("search by name") : field_ == Address ? _("add by address") : "Podcast Index";
    default:       return "";
    }
}

void PodcastPage::start_typing(Field f) {
    level_ = Typing;
    field_ = f;
    text_ = f == Key ? key_.key : f == Secret ? key_.secret : "";
}

void PodcastPage::ask(Action a) {
    action_ = a;
    if (!key_works_) {
        open_form(a);
        return;
    }
    if (a == Search && term_.empty()) {
        start_typing(Term);
        return;
    }
    level_ = Found;
    checking_ = false;
    found_.clear();
    kept_ = app::read_shows();
    if (a == Search) source_.ask_search(term_, key_);
    else source_.ask_popular(key_);
}

void PodcastPage::open_form(Action then) {
    action_ = then;
    level_ = Form;
    form_row_ = key_.key.empty() ? KeyRow : key_.secret.empty() ? SecretRow : CheckRow;
    if (!checking_) checked_ = State::Here;
}

void PodcastPage::check() {
    if (key_.key.empty() || key_.secret.empty()) {
        start_typing(key_.key.empty() ? Key : Secret);
        return;
    }
    checking_ = true;
    source_.ask_popular(key_);
}

void PodcastPage::open_show(const app::Show& s, Level from) {
    checking_ = false;
    from_ = from;
    level_ = Episodes;
    show_ = s;
    source_.ask_episodes(s, key_);
    source_.answer(answer_, version_);
    merge();            /* what is on the card, at once */
}

std::string PodcastPage::activate(int row) {
    if (row < 0) return "";
    if (level_ == Top) {
        top_row_ = row;
        const int n = static_cast<int>(top_.size());
        if (row < n) {
            open_show(top_[static_cast<size_t>(row)], Top);
        } else if (row - n == Add) {
            start_typing(Address);
        } else if (row - n < ActionCount) {
            term_.clear();
            ask(static_cast<Action>(row - n));
        } else {
            open_form(Add);
        }
        return "";
    }
    if (level_ == Form) {
        form_row_ = row;
        if (row == CheckRow) check();
        else start_typing(row == KeyRow ? Key : Secret);
        return "";
    }
    if (level_ == Found) {
        found_row_ = row;
        if (row < static_cast<int>(found_.size())) open_show(found_[static_cast<size_t>(row)], Found);
        return "";
    }
    if (level_ != Episodes || row >= static_cast<int>(items_.size())) return "";
    const Item& i = items_[static_cast<size_t>(row)];
    if (!i.path.empty()) {
        chosen_.clear();
        return i.path;
    }
    /* Having one of its episodes is keeping it, as on the Tab5. */
    if (!kept(show_) && app::keep_show(show_)) kept_ = app::read_shows();
    chosen_ = i.url;
    downloads_.add(i.url, app::show_folder(show_), i.file);
    return "";
}

int PodcastPage::up() {
    if (level_ == Episodes && from_ == Found) {
        level_ = Found;
        kept_ = app::read_shows();
        return found_row_;
    }
    if (level_ == Typing && (field_ == Key || field_ == Secret)) {
        level_ = Form;
        return form_row_;
    }
    level_ = Top;
    read_top();
    return std::min(top_row_, static_cast<int>(top_.size()) + ActionCount - (key_works_ ? 1 : 0));
}

void PodcastPage::type(uint32_t key) {
    if (key == LV_KEY_BACKSPACE) {
        if (!text_.empty()) text_.pop_back();
        return;
    }
    if (key != LV_KEY_ENTER) {
        if (key >= ' ' && key < 0x7f && text_.size() < kMaxText && (key != ' ' || (field_ == Term && !text_.empty()))) {
            text_ += static_cast<char>(key);
        }
        return;
    }
    while (!text_.empty() && text_.back() == ' ') text_.pop_back();
    if (text_.empty()) return;
    switch (field_) {
    case Term:
        term_ = text_;
        ask(Search);
        break;
    case Address: {
        app::Show s;
        s.url = text_.find("://") == std::string::npos ? "https://" + text_ : text_;
        if (podparse_feed_url_ok(s.url.c_str())) open_show(s, Top);
        break;
    }
    case Key:
        key_.key = text_;
        checking_ = false;
        checked_ = State::Here;
        if (key_.secret.empty()) {
            form_row_ = SecretRow;
            start_typing(Secret);
        } else {
            open_form(action_);
        }
        break;
    case Secret:
        key_.secret = text_;
        checking_ = false;
        checked_ = State::Here;
        open_form(action_);
        break;
    }
}

PodcastPage::Keep PodcastPage::toggle_keep(int row) {
    const std::vector<app::Show>& from = level_ == Top ? top_ : found_;
    const app::Show* s = level_ == Episodes ? &show_ : nullptr;
    if ((level_ == Top || level_ == Found) && row >= 0 && row < static_cast<int>(from.size())) s = &from[static_cast<size_t>(row)];
    if (!s || s->title.empty() || (level_ == Episodes && !s->id && answer_.state != State::Here && !kept(*s))) return Keep::Nothing;
    const bool was = kept(*s), ok = was ? app::drop_show(*s) : app::keep_show(*s);
    kept_ = app::read_shows();
    return !ok ? Keep::Failed : was ? Keep::Dropped : Keep::Kept;
}

PodcastPage::Remove PodcastPage::remove(int row, std::string& path) {
    if (level_ != Episodes || row < 0 || row >= static_cast<int>(items_.size())) return Remove::Nothing;
    const Item i = items_[static_cast<size_t>(row)];
    if (i.path.empty()) {
        if (downloads_.look(i.url).state == Downloads::State::None) return Remove::Nothing;
        downloads_.cancel(i.url);
        if (chosen_ == i.url) chosen_.clear();
        return Remove::Stopped;
    }
    path = i.path;
    if (remove_ != i.path || lv_tick_elaps(remove_at_) > kAskMs) {
        remove_ = i.path;
        remove_at_ = lv_tick_get();
        return Remove::Ask;
    }
    remove_.clear();
    if (std::remove(i.path.c_str()) != 0) return Remove::Nothing;
    merge();
    return Remove::Removed;
}

PodcastPage::News PodcastPage::news() {
    look();
    News n;
    n.key = std::exchange(key_news_, false);
    Downloads::Item i;
    if (!downloads_.take_ended(i)) return n;
    n.state = i.state;
    n.name = i.file;
    if (i.url == chosen_) {
        chosen_.clear();
        n.play = i.path;
    }
    if (level_ == Episodes) merge();
    return n;
}

} // namespace ui
