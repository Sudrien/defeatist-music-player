/*
 * podcast_page.h -- what the Podcast tab holds: the podcasts kept, a
 * search, and a podcast's episodes, which are fetched to the card and
 * played from there. As radio_page.h, shell.cpp shows its rows and gives
 * it the keys.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "downloads.h"
#include "list_view.h"
#include "player_engine.h"
#include "pod_source.h"
#include "podcasts.h"

namespace ui {

class PodcastPage {
public:
    PodcastPage();

    std::vector<Row> rows(const engine::PlayerStatus& s);
    std::string empty() const;
    std::string title() const;              /* "" on the first level */
    bool inside() const { return level_ != Top; }
    bool opens() const { return level_ == Top || level_ == Found; }     /* a row goes further in */

    /* Enter on a row: a file to play, or "" -- it went further in, or the
     * episode is on its way. */
    std::string activate(int row);
    int up();                               /* out again: the row to be on */
    void shown();                           /* the tab was chosen: look again */

    bool typing() const { return level_ == Typing; }
    void type(uint32_t key);

    enum class Keep { Nothing, Kept, Dropped, Failed };
    Keep toggle_keep(int row);
    /* Fn and Del: a download stopped, or an episode deleted, if it is asked
     * twice. */
    enum class Remove { Nothing, Stopped, Ask, Removed };
    Remove remove(int row, std::string& path);

    /* Four times a second, whatever tab shows. An episode that has come, or
     * has not: its name, and the file if it was the last one chosen. */
    struct News { net::Downloads::State state = net::Downloads::State::None; std::string name, play; };
    News news();

private:
    enum Level { Top, Found, Episodes, Typing };
    enum Field { Term, Address, Key, Secret };
    enum Action { Search, Popular, Add, ActionCount };

    struct Item { std::string title, url, file, path; int duration; };

    void read_top();
    void look();
    void merge();
    void ask(Action a);
    void start_typing(Field f);
    void open_show(const app::Show& s, Level from);
    bool kept(const app::Show& s) const;

    net::PodSource source_;
    net::Downloads downloads_;
    net::PodSource::Answer answer_;
    uint32_t version_ = 0;

    Level level_ = Top, from_ = Top;
    int top_row_ = 0, found_row_ = 0;
    std::vector<app::Show> top_, kept_;     /* top_: as it was when come to */
    std::vector<app::Show> found_;
    Action action_ = Search;
    app::Show show_;
    std::vector<Item> items_;
    std::string term_, text_;
    Field field_ = Term;
    app::IndexKey key_;
    bool key_tried_ = true;                 /* false: typed, and not yet known to work */
    std::string chosen_;                    /* to play when it has come */
    std::string remove_;                    /* asked once */
    uint32_t remove_at_ = 0;
};

} // namespace ui
