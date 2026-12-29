/*
 * music_page.h -- the listener's music server, a place in the Files page:
 * its artists, their albums, the newest, a search. An album's songs are
 * fetched to the card and played from there. As podcast_page.h, shell.cpp
 * shows its rows and gives it the keys.
 *
 * While there is no login, it is a form for one.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

#include "downloads.h"
#include "list_view.h"
#include "music_server.h"
#include "music_source.h"
#include "player_engine.h"

namespace ui {

class MusicPage {
public:
    MusicPage();

    std::vector<Row> rows(const engine::PlayerStatus& s);
    std::string empty() const;
    std::string title() const;
    bool inside() const { return typing_ || levels_.size() > 1; }
    bool opens() const { return !typing_ && levels_.back().kind != Songs; }     /* a row goes further in */

    /* Enter on a row: a file to play, or "" -- it went further in, or the
     * song is on its way. */
    std::string activate(int row);
    int up();                               /* out again: the row to be on */
    int row() const { return levels_.back().row; }      /* where Enter has led */
    void shown();                           /* it was come to: look again */

    bool typing() const { return typing_; }
    void type(uint32_t key);

    /* Fn and Del on a song on its way: no longer. */
    bool stop(int row);

    /* Four times a second, whatever shows. A song that has come, or has not. */
    struct News {
        net::Downloads::State state = net::Downloads::State::None;
        std::string path, folder;
        std::string album;                  /* the last of those on their way: what to say has come */
        bool chosen = false;                /* it was the last one Enter was pressed on */
        bool login = false, kept = false;   /* one works, and is kept */
    };
    News news();

private:
    enum Kind { Top, Form, Artists, Albums, Songs };
    enum TopRow { ByArtist, Newest, BySearch, Login, TopCount };
    enum FormRow { Address, User, Password, Check };
    static constexpr int kSearch = -1;      /* typed for, besides the form's */

    struct Level {
        Kind kind;
        std::string title;                  /* "": the server's */
        net::MusicSource::Answer answer = {};
        int row = 0;
        std::vector<bool> here = {};        /* which songs are on the card */
    };

    void look();
    void look_at_card();
    void ask(Level l, net::MusicSource::What what, const std::string& about = "");
    void start_typing(int field);
    void check();
    bool wanted(const net::Song& s);        /* on its way */
    void fetch(const net::Song& s);

    net::MusicSource source_;
    net::Downloads downloads_;
    app::MusicServer server_;               /* one that works */
    app::MusicServer tried_;
    net::MusicSource::Answer answer_;
    uint32_t version_ = 0;

    std::vector<Level> levels_;             /* never none */
    size_t asked_ = 0;                      /* how many there were with the one an answer is for; 0: none waits */
    bool typing_ = false;
    int field_ = kSearch;
    std::string text_, term_;
    std::string address_, user_, password_; /* the form's */
    bool checking_ = false, login_news_ = false, login_kept_ = false;
    net::MusicSource::State checked_ = net::MusicSource::State::Here;
    std::string chosen_;                    /* to play when it has come */
};

} // namespace ui
