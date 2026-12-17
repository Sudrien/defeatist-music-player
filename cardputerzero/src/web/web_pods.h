/*
 * web_pods.h -- the page's podcasts and Podcast Index key (/pod*, /podindex),
 * answered as the Tab5's remote.c does. Where that has Podcast Index's
 * categories, this has the podcasts kept and the most listened.
 *
 * Its lists are its own, so that the screen and a browser do not take them
 * from each other; the downloads are the screen's. Each call is from a
 * connection's thread.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>

#include "downloads.h"
#include "http_server.h"
#include "pod_source.h"

namespace web {

class WebPods {
public:
    explicit WebPods(net::Downloads& downloads);

    bool mine(const std::string& path) const { return path == "/podindex" || path.rfind("/pod", 0) == 0; }
    Response answer(const Request& q);
    /* A key that works has been given and is kept: said once. */
    bool take_key() { return key_news_.exchange(false); }

private:
    enum class Asked { Nothing, Popular, Search, Episodes, Added, Key };

    std::string download();                         /* "dl":{...},"vols":[...] */
    Response said(const char* what, const std::string& extra = "");
    Response key(const Request& q);
    Response list(const Request& q);
    Response fetch_episode(const Request& q);
    Response add(const Request& q);
    Response search(const Request& q);
    Response control(const Request& q);
    void look();
    int64_t number(const app::Show& s);             /* the page's word for one */

    std::mutex m_;
    net::Downloads& downloads_;
    net::PodSource source_;
    net::PodSource::Answer answer_;
    uint32_t version_ = 0;
    Asked asked_ = Asked::Nothing;                  /* what answer_ is to */
    bool waiting_ = false;
    int64_t of_ = 0;                                /* Episodes': whose */
    std::string address_, term_;                    /* Added's, Search's */
    std::map<int64_t, app::Show> shows_;            /* each number given out */

    app::IndexKey key_;
    enum { None, Checking, Working, Refused, Unreachable, Failed } key_state_ = None;
    std::atomic<bool> key_news_{false};

    struct { std::string url, folder, file, title; int64_t id = 0; } last_;     /* downloaded from here */
};

/* `s` as a JSON string, its quotes with it. */
std::string json(const std::string& s);
/* A field of a form, "" if it is not there or longer than `most`. */
std::string field(const std::string& body, const char* name, size_t most);

} // namespace web
