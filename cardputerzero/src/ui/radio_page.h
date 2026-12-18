/*
 * radio_page.h -- what the Radio tab holds: the stations kept, the
 * directory's lists, and a search. shell.cpp shows its rows and gives it
 * the keys; it plays nothing itself.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

#include "directory.h"
#include "list_view.h"
#include "player_engine.h"

namespace ui {

class RadioPage {
public:
    std::vector<Row> rows(const engine::PlayerStatus& s);
    std::string empty() const;              /* what no rows say */
    std::string title() const;              /* "" on the first level */
    bool inside() const { return level_ != Menu; }

    /* Enter on a row: a station to play, or null when it went further in. */
    const station_t* activate(int row);
    /* Out again: the row to be on. */
    int up();

    /* While a search, or a station's address and name, is typed every key
     * is its. */
    bool typing() const { return level_ == Typing; }
    void type(uint32_t key);                /* a character, Backspace or Enter */

    /* Keep the station on a row, or no longer. */
    enum class Keep { NoStation, Kept, Dropped, Failed };
    Keep toggle_keep(int row);

    /* The one after or before what plays, in the list it was chosen from. */
    const station_t* step(const std::string& url, int by);
    /* Heard: the directory is told, once for each time it is chosen. */
    void heard(const std::string& url);

private:
    enum Level { Menu, List, Typing };
    enum Field { Term, Url, Name };         /* what is typed */
    void open_list(int row);
    void type_entry(uint32_t key);          /* Url and Name */

    net::Directory directory_;
    Level level_ = Menu;
    int menu_row_ = 0;
    bool own_ = false;                      /* the list is the kept ones */
    net::Directory::State state_ = net::Directory::State::Here;
    uint32_t version_ = 0;
    std::vector<station_t> list_, kept_, from_;
    station_t playing_{};
    bool told_ = true;
    std::string term_;
    Field field_ = Term;
    std::string text_;                      /* the address, then the name */
    std::string url_;                       /* the address, once Enter took it */
    std::string said_;                      /* why the last address was not taken */
};

} // namespace ui
