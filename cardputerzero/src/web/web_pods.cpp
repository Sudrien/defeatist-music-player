/* SPDX-License-Identifier: MIT */
#include "web_pods.h"

#include <cstdlib>
#include <vector>

#include "podcasts.h"
#include "podparse.h"

extern "C" {
#include "i18n.h"
#include "portalweb.h"
#include "remoteproto.h"
}

namespace web {
namespace {

/* The two rows that stand where the Tab5 has categories. */
constexpr int64_t kKept = 1, kPopular = 2, kSearch = -1;

/* A number for what has only an address: the same each time, and one that
 * JavaScript holds whole. */
int64_t hash(const std::string& s) {
    uint64_t h = 14695981039346656037u;
    for (const char c : s) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211u;
    return static_cast<int64_t>(h & ((uint64_t{1} << 52) - 1)) + 2;
}

std::string num(int64_t v) { return std::to_string(v); }

Response reply(std::string body) {
    Response r;
    r.body = std::move(body);
    r.headers.emplace_back("Cache-Control", "no-store");
    return r;
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

} // namespace

std::string json(const std::string& s) {
    std::vector<char> b(s.size() * 6 + 4);
    const size_t n = remoteproto_json_str(s.c_str(), b.data(), b.size());
    return n ? std::string(b.data(), n) : "\"\"";
}

std::string field(const std::string& body, const char* name, size_t most) {
    std::vector<char> b(most + 1);
    return portalweb_field(body.data(), body.size(), name, b.data(), b.size()) ? b.data() : "";
}

WebPods::WebPods(net::Downloads& downloads) : downloads_(downloads) {}

int64_t WebPods::number(const app::Show& s) {
    const int64_t n = s.id ? s.id : -hash(s.url);
    if (shows_.size() > 5000) shows_.clear();
    shows_[n] = s;
    return n;
}

/* What has been answered since. */
void WebPods::look() {
    const uint32_t before = version_;
    source_.answer(answer_, version_);
    if (version_ == before || answer_.state == net::PodSource::State::Asking) return;
    waiting_ = false;
    const bool refused = answer_.state == net::PodSource::State::Refused;
    if (asked_ == Asked::Key) {
        if (refused) key_state_ = Refused;
        else if (answer_.state != net::PodSource::State::Here) key_state_ = Unreachable;
        else key_state_ = app::write_index_key(key_) ? Working : Failed;
        if (key_state_ == Working) key_news_ = true;
        asked_ = Asked::Popular;        /* the question was that list */
    }
}

Response WebPods::answer(const Request& q) {
    std::lock_guard<std::mutex> l(m_);
    look();
    const bool post = q.method == "POST";
    if (q.path == "/podindex") return key(q);
    if (q.path == "/pod" && !post) return list(q);
    if (q.path == "/pod/dl" && post) return fetch_episode(q);
    if (q.path == "/pod/add" && post) return add(q);
    if (q.path == "/pod/search" && post) return search(q);
    if (q.path == "/pod/ctl" && post) return control(q);
    Response r;
    r.status = 404;
    return r;
}

/* ------------------------------------------------------------------ */

Response WebPods::key(const Request& q) {
    const char* said = "";
    if (key_state_ != Checking && key_state_ != Working) {      /* it may have been given on the screen */
        if (const app::IndexKey k = app::read_index_key(); !k.key.empty()) {
            key_ = k;
            key_state_ = Working;
        }
    }
    if (q.method == "POST") {
        const app::IndexKey k = {trimmed(field(q.body, "key", 200)), trimmed(field(q.body, "secret", 200))};
        if (key_state_ == Working) said = "locked";
        else if (!podparse_key_ok(k.key.c_str(), k.secret.c_str())) said = "invalid";
        else if (waiting_) said = "busy";
        else {
            key_ = k;
            key_state_ = Checking;
            asked_ = Asked::Key;
            waiting_ = true;
            source_.ask_popular(key_);
        }
    }
    static constexpr const char* names[] = {"none", "checking", "working", "refused", "unreachable", "failed"};
    return reply(std::string("{\"state\":\"") + names[key_state_] + "\",\"key\":" + json(key_state_ == Working ? key_.key : "") +
                 ",\"http\":0,\"said\":\"" + said + "\"}");
}

std::string WebPods::download() {
    using State = net::Downloads::State;
    net::Downloads::Item i = last_.url.empty() ? net::Downloads::Item{} : downloads_.look(last_.url);
    bool mine = !last_.url.empty() && i.state != State::None;
    const char* st = "idle";
    if (last_.url.empty()) i.state = State::None;
    if (i.state == State::None || i.state == State::Failed || i.state == State::Full) {
        if (const auto now = downloads_.current(); now.state != State::None) i = now, mine = false;      /* the screen's */
    }
    switch (i.state) {
    case State::Waiting: case State::Running: st = "running"; break;
    case State::Failed: case State::Full:     st = "failed"; break;
    case State::Done:                         st = "done"; break;
    case State::None:
        if (last_.url.empty()) break;
        mine = true;
        if (app::read_episodes({0, "", last_.folder}).count(last_.file)) st = "done";
        break;
    }
    const bool again = mine && std::string(st) == "failed";
    return std::string("\"dl\":{\"st\":\"") + st + "\",\"id\":" + num(mine ? last_.id : 0) + ",\"got\":" + num(i.got) + ",\"total\":" + num(i.whole) +
           ",\"t\":" + json(mine ? last_.title : i.file) + ",\"again\":" + (again ? "true" : "false") + "},\"vols\":[{\"v\":0,\"n\":\"Podcasts\"}]";
}

Response WebPods::said(const char* what, const std::string& extra) {
    return reply(std::string("{\"said\":\"") + what + "\"," + extra + download() + "}");
}

/* GET /pod?l=c|f|e|d[&id=N][&go=1]: as remote.c's h_pod() says. */
Response WebPods::list(const Request& q) {
    const std::string l = q.param("l");
    const char kind = l.empty() ? 'c' : l[0];
    const int64_t id = std::strtoll(q.param("id").c_str(), nullptr, 10);
    const bool go = !q.param("go").empty();
    std::string out = "{" + download();
    if (kind == 'd') return reply(out + "}");
    const auto done = [&](const char* state, const std::string& rows = "") { return reply(out + ",\"list\":\"" + state + "\",\"rows\":[" + rows + "]}"); };
    std::string rows;
    const auto row = [&](int64_t n, const std::string& title, const std::string& more = "") {
        rows += (rows.empty() ? "{\"id\":" : ",{\"id\":") + num(n) + ",\"t\":" + json(title) + more + "}";
    };
    const auto show = [&](const app::Show& s) { row(number(s), s.title); };

    if (kind != 'e' && kind != 'f') {
        row(kKept, _("the podcasts kept"));
        row(kPopular, _("most listened"));
        return done("ready", rows);
    }
    if (kind == 'f' && id == kKept) {
        for (const auto& s : app::read_shows()) show(s);
        return done("ready", rows);
    }

    const Asked what = kind == 'e' ? Asked::Episodes : id == kSearch ? Asked::Search : Asked::Popular;
    const bool same = asked_ == what && (what != Asked::Episodes || of_ == id);
    const auto k = app::read_index_key();
    if (!same || (go && !waiting_ && (answer_.state != net::PodSource::State::Here || what == Asked::Episodes))) {
        if (!go || (what == Asked::Search && term_.empty())) return done("other");
        if (waiting_ && asked_ == Asked::Key) return done("wait");
        if (what == Asked::Episodes) {
            if (!shows_.count(id)) for (const auto& s : app::read_shows()) number(s);       /* the program was started again */
            const auto s = shows_.find(id);
            if (s == shows_.end()) return done("failed");
            if (s->second.id && k.key.empty()) return done("nokey");
            source_.ask_episodes(s->second, k);
        } else {
            if (k.key.empty()) return done("nokey");
            if (what == Asked::Search) source_.ask_search(term_, k);
            else source_.ask_popular(k);
        }
        asked_ = what;
        of_ = id;
        waiting_ = true;
        return done("loading");
    }
    if (waiting_) return done("loading");
    if (answer_.state != net::PodSource::State::Here) return done("failed");
    if (what == Asked::Episodes) {
        for (const auto& e : answer_.episodes) {
            row(hash(e.url), e.title, ",\"d\":" + num(e.published) + ",\"len\":" + num(e.duration) + ",\"size\":" + num(e.size));
        }
    } else {
        for (const auto& s : answer_.shows) show(s);
    }
    return done("ready", rows);
}

/* feed=N&ep=N: one of the list that was asked for last. Its podcast is kept
 * by it, as it is when one is chosen on the screen. */
Response WebPods::fetch_episode(const Request& q) {
    const int64_t feed = std::strtoll(field(q.body, "feed", 24).c_str(), nullptr, 10);
    const int64_t ep = std::strtoll(field(q.body, "ep", 24).c_str(), nullptr, 10);
    if (!feed || !ep) return said("invalid");
    if (asked_ != Asked::Episodes || waiting_ || of_ != feed) return said("gone");
    for (const auto& e : answer_.episodes) {
        if (hash(e.url) != ep) continue;
        const app::Show& s = answer_.show;
        if (app::read_episodes(s).count(e.file)) return said("have");
        app::keep_show(s);
        last_ = {e.url, s.title, e.file, e.title, ep};
        downloads_.add(e.url, app::show_folder(s), e.file);
        return said("");
    }
    return said("gone");
}

/* url=<a feed's address>: the page asks again while it is "looking". */
Response WebPods::add(const Request& q) {
    const std::string url = trimmed(field(q.body, "url", 500));
    if (!podparse_feed_url_ok(url.c_str())) return said("invalid");
    if (field(q.body, "vol", 8) != "0") return said("novol");
    if (asked_ != Asked::Added || address_ != url) {
        if (waiting_ && asked_ == Asked::Key) return said("wait");
        source_.ask_episodes({0, url, ""}, {});
        asked_ = Asked::Added;
        address_ = url;
        waiting_ = true;
    }
    if (waiting_) return said("looking");
    if (answer_.state != net::PodSource::State::Here) {
        asked_ = Asked::Nothing;
        return said("nofeed");
    }
    const app::Show s = {0, url, answer_.show.title};
    if (!app::keep_show(s)) {
        asked_ = Asked::Nothing;
        return said("failed");
    }
    asked_ = Asked::Episodes;           /* which these are */
    of_ = number(s);
    answer_.show = s;
    return said("added", "\"id\":" + num(of_) + ",\"title\":" + json(s.title) + ",");
}

Response WebPods::search(const Request& q) {
    const std::string term = trimmed(field(q.body, "q", 100));
    char encoded[512];
    if (term.empty() || !podparse_term(term.c_str(), encoded, sizeof encoded)) return said("invalid");
    const auto k = app::read_index_key();
    if (k.key.empty()) return said("nokey");
    if (waiting_ && asked_ == Asked::Key) return said("wait");
    source_.ask_search(term, k);
    term_ = term;
    asked_ = Asked::Search;
    waiting_ = true;
    return said("looking");
}

Response WebPods::control(const Request& q) {
    const std::string what = field(q.body, "do", 16);
    if (what == "cancel") {
        auto i = last_.url.empty() ? net::Downloads::Item{} : downloads_.look(last_.url);
        if (last_.url.empty() || i.state == net::Downloads::State::None) i = downloads_.current();
        if (i.state == net::Downloads::State::None) return said("idle");
        downloads_.cancel(i.url);
        if (i.url == last_.url) last_ = {};
        return said("");
    }
    if (what == "again") {
        if (last_.url.empty()) return said("idle");
        downloads_.add(last_.url, app::show_folder({0, "", last_.folder}), last_.file);
        return said("");
    }
    return said("invalid");
}

} // namespace web
