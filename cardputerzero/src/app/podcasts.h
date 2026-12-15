/*
 * podcasts.h -- the podcasts kept, in the Tab5's layout (podpath.h), so
 * that a card or a folder goes between the two:
 *
 *   ~/Podcasts/<podcast>/.podcast                   where it comes from
 *   ~/Podcasts/<podcast>/<YYYY-MM-DD> <episode>.mp3
 *   ~/Podcasts/.partial/<podcast>/<...>.part        one on its way
 *
 * Here too are the two things of the listener's own: how far into each
 * episode, and the Podcast Index key.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace app {

struct Show {
    int64_t id = 0;             /* Podcast Index's, or 0 */
    std::string url;            /* then the feed's address */
    std::string title;
    bool is(const Show& o) const { return id ? id == o.id : !o.id && url == o.url; }
};

std::string podcasts_root();
std::string show_folder(const Show& s);
std::vector<Show> read_shows();         /* by name */
bool keep_show(const Show& s);
/* No longer kept: what was downloaded stays, and its folder with it. */
bool drop_show(const Show& s);

/* The episodes there are: name without extension -> path. */
std::map<std::string, std::string> read_episodes(const Show& s);

/* Seconds into each episode, in $XDG_STATE_HOME/defeatist/positions. Only
 * files under podcasts_root() are remembered. */
class Positions {
public:
    Positions();
    ~Positions() { save(); }
    uint32_t of(const std::string& path) const;
    void note(const std::string& path, uint64_t ms, uint32_t len_sec);
    void save();                        /* if anything changed */
private:
    std::vector<std::pair<std::string, uint32_t>> at_;      /* the latest last */
    bool changed_ = false;
};

/* $XDG_CONFIG_HOME/defeatist/podcastindex: the key on one line, the secret
 * on the next. The listener's, as podauth.h says why; 0600. */
struct IndexKey { std::string key, secret; };
IndexKey read_index_key();
bool write_index_key(const IndexKey& k);

} // namespace app
