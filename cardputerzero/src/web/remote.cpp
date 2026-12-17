/* SPDX-License-Identifier: MIT */
#include "remote.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "folder.h"
#include "podcasts.h"
#include "settings.h"
#include "stations.h"
#include "track_info.h"
#include "web_page.h"

extern "C" {
#include "i18n.h"
#include "lanpeer.h"
#include "mpdqueue.h"
#include "playlist.h"
#include "portalweb.h"
}

namespace web {
namespace {

const char* TAG = "remote";

/* remote.c's. */
constexpr int64_t kPosEveryUs = 10 * 1000000, kPosSlipSec = 2, kRetryUs = 5 * 1000000;
constexpr size_t kFrame = 24 * 1024, kJson = 8192, kMaxRows = 4096, kMaxPresses = 64;
constexpr const char* kCookie = "dmp_ok";
constexpr const char* kTicket = "dmp_ask";
constexpr const char* kCookieAttrs = "; Path=/; Secure; HttpOnly; SameSite=Strict";

std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += "0123456789abcdef"[p[i] >> 4];
        s += "0123456789abcdef"[p[i] & 15];
    }
    return s;
}

bool unhex(const std::string& s, uint8_t* out, size_t n) {
    if (s.size() != n * 2 || s.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
    for (size_t i = 0; i < n; i++) out[i] = static_cast<uint8_t>(std::stoi(s.substr(i * 2, 2), nullptr, 16));
    return true;
}

std::string config(const char* name) { return app::Settings::path().substr(0, app::Settings::path().rfind('/') + 1) + name; }

/* ---- where a connection is from (lanpeer.h) ---------------------------- */

bool bytes_of(const sockaddr_storage& a, uint8_t out[16], bool& v4) {
    if (a.ss_family == AF_INET) {
        std::memcpy(out, &reinterpret_cast<const sockaddr_in&>(a).sin_addr, 4);
        v4 = true;
        return true;
    }
    if (a.ss_family != AF_INET6) return false;
    const auto* b = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6&>(a).sin6_addr);
    const uint8_t* m = lanpeer_v4_mapped(b);
    v4 = m != nullptr;
    std::memcpy(out, m ? m : b, m ? 4 : 16);
    return true;
}

/* On the network of the interface that it came in by. A tunnel is not one:
 * its far side is anywhere. */
bool peer_on_link(int fd) {
    sockaddr_storage l{}, p{};
    socklen_t ln = sizeof l, pn = sizeof p;
    uint8_t mine[16], peer[16];
    bool l4 = false, p4 = false;
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&l), &ln) != 0 || getpeername(fd, reinterpret_cast<sockaddr*>(&p), &pn) != 0) return false;
    if (!bytes_of(l, mine, l4) || !bytes_of(p, peer, p4) || l4 != p4) return false;

    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return false;
    std::string name;
    bool ok = false;
    uint8_t own[16][16];
    int n = 0;
    const auto v6 = [](const ifaddrs* i) { return reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(i->ifa_addr)->sin6_addr); };
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || (i->ifa_flags & IFF_POINTOPOINT)) continue;
        if (l4 && i->ifa_addr->sa_family == AF_INET && i->ifa_netmask) {
            const auto* a = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr);
            const auto* m = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(i->ifa_netmask)->sin_addr);
            /* The loopback interface has all of 127, and one address. */
            if (std::memcmp(a, mine, 4) == 0 || ((i->ifa_flags & IFF_LOOPBACK) && mine[0] == 127)) ok = ok || lanpeer_v4_on_link(peer, a, m);
        } else if (!l4 && i->ifa_addr->sa_family == AF_INET6 && std::memcmp(v6(i), mine, 16) == 0) {
            name = i->ifa_name;
        }
    }
    if (!l4 && !name.empty()) {
        for (const ifaddrs* i = all; i && n < 16; i = i->ifa_next) {
            if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET6 && name == i->ifa_name) std::memcpy(own[n++], v6(i), 16);
        }
        ok = std::memcmp(peer, mine, 16) == 0 || lanpeer_v6_on_link(peer, own, n);
    }
    freeifaddrs(all);
    return ok;
}

std::string written(const uint8_t a[16]) {
    char b[INET6_ADDRSTRLEN] = "";
    const uint8_t* m = lanpeer_v4_mapped(a);
    inet_ntop(m ? AF_INET : AF_INET6, m ? m : a, b, sizeof b);
    return b;
}

Response reply(std::string body, int status = 200) {
    Response r;
    r.status = status;
    r.body = std::move(body);
    r.headers.emplace_back("Cache-Control", "no-store");
    return r;
}

std::string home() {
    const char* h = std::getenv("HOME");
    return h && *h == '/' ? h : "";
}

bool under(const std::string& path, const std::string& dir) {
    return !dir.empty() && path.compare(0, dir.size(), dir) == 0 && (path.size() == dir.size() || path[dir.size()] == '/');
}

/* The folders that stand for one real one, the innermost first. */
std::vector<std::pair<std::string, std::string>> roots() {
    return {{"/music", home() + "/Music"}, {"/podcasts", app::podcasts_root()}, {"/home", home()}};
}

/* The drives that are mounted, as the screen has them. */
std::vector<app::Entry> drives() {
    std::vector<app::Entry> v;
    for (auto& e : app::places()) {
        if (e.device.empty() && e.path != home() && e.path != home() + "/Music") v.push_back(std::move(e));
    }
    return v;
}

} // namespace

std::string Remote::shown_path(const std::string& real) {
    std::string out;
    for (const auto& d : drives()) if (under(real, d.path)) out = "/drive/" + d.name + real.substr(d.path.size());
    if (out.empty() && !home().empty()) {
        for (const auto& [name, dir] : roots()) {
            if (under(real, dir)) {
                out = name + real.substr(dir.size());
                break;
            }
        }
    }
    return remoteproto_path_ok(out.c_str(), out.size()) ? out : "";
}

std::string Remote::real_path(const std::string& shown) {
    /* Nothing hidden: not in a listing, and so not by name. */
    if (!remoteproto_path_ok(shown.c_str(), shown.size()) || shown.find("/.") != std::string::npos || home().empty()) return "";
    for (const auto& [name, dir] : roots()) if (under(shown, name)) return dir + shown.substr(name.size());
    for (const auto& d : drives()) if (const std::string name = "/drive/" + d.name; under(shown, name)) return d.path + shown.substr(name.size());
    return "";
}

/* ------------------------------------------------------------------ */

Remote::Remote(net::Downloads& downloads)
    : pods_(downloads), server_({peer_on_link, [this](const Request& q) { return request(q); },
                                 [this](const Request& q) { return !refuse(q) && browser_ok(q); },
                                 [this](int id, const std::string& s) { said(id, s); }}) {
    load_allowed();
}

Remote::~Remote() { server_.stop(); }

void Remote::set(bool on, int port) {
    if (on == on_ && port == port_) return;
    server_.stop();
    {
        std::lock_guard<std::mutex> l(m_);
        presses_.clear();
        pending_ = {};
    }
    on_ = on;
    port_ = port;
    state_ = State::Off;
    tried_us_ = 0;
    look();
}

void Remote::look() {
    if (!on_ || state_ == State::On) return;
    const int64_t now = esp_timer_get_time();
    if (tried_us_ && now - tried_us_ < kRetryUs) return;
    const bool again = tried_us_ != 0;
    tried_us_ = now;
    const std::string pem = config("remote.pem");
    const int e = certificate(pem, print_) ? server_.start(port_, pem) : -1;
    state_ = e == 0 ? State::On : e == EADDRINUSE ? State::PortTaken : e == EACCES ? State::PortNotAllowed : State::Failed;
    fresh_ = true;
    queue_at_ = -2;
    if (e == 0) ESP_LOGI(TAG, "up at %s", address().c_str());
    else if (!again) ESP_LOGW(TAG, "not up on port %d: %s", port_, e < 0 ? "no certificate" : std::strerror(e));
}

std::string Remote::address() const {
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return "";
    std::string at;
    int best = 0;
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT))) continue;
        const std::string name = i->ifa_name;
        /* A network's, before one that a container made here. */
        const int good = name.rfind("wl", 0) == 0 ? 3 : name.rfind("e", 0) == 0 || name.rfind("usb", 0) == 0 ? 2 : 1;
        if (good <= best) continue;
        char b[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr, b, sizeof b);
        at = b;
        best = good;
    }
    freeifaddrs(all);
    return at.empty() ? "" : "https://" + at + (port_ == 443 ? "" : ":" + std::to_string(port_));
}

/* ---- which browsers (approvelist.h) ------------------------------------- */

void Remote::load_allowed() {
    std::ifstream f(config("browsers"));
    uint8_t key[APPROVE_KEY];
    for (std::string line; std::getline(f, line);) if (unhex(line, key, sizeof key)) approve_list_add(&list_, key);
}

/* A line each, the latest last. m_ is held. */
void Remote::save_allowed() const {
    std::vector<approve_slot_t> all;
    for (const auto& s : list_.s) if (s.seq) all.push_back(s);
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.seq < b.seq; });
    const std::string path = config("browsers"), tmp = path + ".new";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    unlink(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    FILE* f = fd < 0 ? nullptr : fdopen(fd, "w");
    bool ok = f != nullptr;
    for (const auto& s : all) ok = ok && std::fprintf(f, "%s\n", hex(s.key, sizeof s.key).c_str()) > 0;
    ok = ok && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f) ok = std::fclose(f) == 0 && ok;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) ESP_LOGW(TAG, "%s cannot be written", path.c_str());
}

bool Remote::browser_ok(const Request& q) const {
    uint8_t token[APPROVE_TOKEN], key[APPROVE_KEY];
    if (!unhex(q.cookie(kCookie), token, sizeof token) || !sha256(token, sizeof token, key)) return false;
    std::lock_guard<std::mutex> l(m_);
    return approve_list_find(&list_, key) >= 0;
}

bool Remote::asking(std::string& who, std::string& code) {
    std::lock_guard<std::mutex> l(m_);
    approve_pend_tick(&pending_, esp_timer_get_time());
    if (pending_.state != APPROVE_WAITING) return false;
    who = written(pending_.addr);
    code = pending_.code;
    return true;
}

void Remote::answer(bool yes) {
    uint8_t token[APPROVE_TOKEN], key[APPROVE_KEY];
    if (yes && (!random_bytes(token, sizeof token) || !sha256(token, sizeof token, key))) yes = false;
    std::lock_guard<std::mutex> l(m_);
    if (!approve_pend_answer(&pending_, yes, yes ? token : nullptr, esp_timer_get_time()) || !yes) return;
    approve_list_add(&list_, key);
    save_allowed();
}

int Remote::allowed() const {
    std::lock_guard<std::mutex> l(m_);
    return approve_list_count(&list_);
}

void Remote::forget() {
    {
        std::lock_guard<std::mutex> l(m_);
        approve_list_clear(&list_);
        pending_ = {};
        save_allowed();
    }
    server_.close_all();
}

/* remote.c's h_pair_get() and h_pair_post(). */
Response Remote::pair(const Request& q) {
    const auto say = [](const char* state, const std::string& code = "") {
        return reply(std::string("{\"state\":\"") + state + (code.empty() ? "\"}" : "\",\"code\":\"" + code + "\"}"));
    };
    if (browser_ok(q)) return say("approved");
    uint8_t ticket[APPROVE_TICKET];
    const bool has = unhex(q.cookie(kTicket), ticket, sizeof ticket);
    const int64_t now = esp_timer_get_time();
    if (q.method == "GET") {
        if (!has) return say("none");
        uint8_t token[APPROVE_TOKEN];
        approve_state_t s;
        {
            std::lock_guard<std::mutex> l(m_);
            s = approve_pend_collect(&pending_, APPROVE_FOR_BROWSER, ticket, now, token);
        }
        if (s == APPROVE_YES) {
            Response r = say("approved");
            r.headers.emplace_back("Set-Cookie", std::string(kCookie) + "=" + hex(token, sizeof token) + "; Max-Age=315360000" + kCookieAttrs);
            r.headers.emplace_back("Set-Cookie", std::string(kTicket) + "=; Max-Age=0" + kCookieAttrs);
            return r;
        }
        char code[5];
        approve_code(ticket, code);
        return s == APPROVE_WAITING ? say("waiting", code) : say(s == APPROVE_NO ? "denied" : "none");
    }
    if (!has && !random_bytes(ticket, sizeof ticket)) return say("none");
    approve_ask_t a;
    {
        std::lock_guard<std::mutex> l(m_);
        a = approve_pend_ask(&pending_, APPROVE_FOR_BROWSER, q.peer.data(), ticket, now);
    }
    if (a == APPROVE_ASK_BUSY) return say("busy");
    if (a == APPROVE_ASK_REFUSED) return say("denied");
    char code[5];
    approve_code(ticket, code);
    Response r = say("waiting", code);
    r.headers.emplace_back("Set-Cookie", std::string(kTicket) + "=" + hex(ticket, sizeof ticket) + "; Max-Age=180" + kCookieAttrs);
    return r;
}

/* ---- the page's requests ------------------------------------------------ */

const char* Remote::refuse(const Request& q) {
    const std::string* origin = q.header("origin");
    const std::string* host = q.header("host");
    return lanpeer_origin_ok(origin ? origin->c_str() : nullptr, host ? host->c_str() : nullptr) ? nullptr : "a page from another site";
}

Response Remote::request(const Request& q) {
    const bool get = q.method == "GET";
    const char* why = refuse(q);
    const bool open = (get && (q.path == "/" || q.path == "/favicon.ico")) || q.path == "/pair";
    if (!why && !open && !browser_ok(q)) why = "a browser not allowed on the player";
    if (why) {
        ESP_LOGW(TAG, "refused a request from %s", why);
        return reply("", 403);
    }
    if (q.path == "/pair") return pair(q);
    if (get && (q.path == "/" || q.path == "/favicon.ico")) {
        Response r;
        const bool page = q.path == "/";
        r.type = page ? "text/html; charset=utf-8" : "image/x-icon";
        r.body.assign(reinterpret_cast<const char*>(page ? web_page : web_icon), page ? web_page_size : web_icon_size);
        if (page) r.headers.emplace_back("Content-Encoding", "gzip");
        r.headers.emplace_back("Cache-Control", page ? "no-cache" : "public, max-age=86400");
        return r;
    }
    if (get && q.path == "/art") return art(q);
    if ((get && q.path == "/stations") || (!get && q.path == "/station")) return stations(q);
    if (pods_.mine(q.path)) return pods_.answer(q);
    return reply("", 404);
}

/* `k` names the cover that is shown now; the page keeps it for good. */
Response Remote::art(const Request& q) {
    std::string path;
    {
        std::lock_guard<std::mutex> l(m_);
        if (!cover_key_.empty() && q.param("k") == cover_key_) path = cover_;
    }
    Response r;
    if (path.empty() || !app::cover_bytes(path, r.body, r.type)) return reply("", 404);
    r.headers.emplace_back("Cache-Control", "private, max-age=31536000, immutable");
    return r;
}

/* remote.c's, with its sentences: the page has them in each language. */
Response Remote::stations(const Request& q) {
    if (q.method == "GET") {
        std::string s = "{\"max\":" + std::to_string(STATIONLIST_MAX) + ",\"list\":[";
        bool first = true;
        for (const auto& st : app::read_stations()) {
            s += (first ? "" : ",") + json(st.name);
            first = false;
        }
        return reply(s + "]}");
    }
    const auto say = [](bool ok, const char* msg) { return reply(std::string(ok ? "{\"ok\":true,\"msg\":" : "{\"ok\":false,\"msg\":") + json(msg) + "}"); };
    station_t s{};
    char name[STATION_NAME_MAX + 16], url[STATION_URL_MAX + 16];
    if (!portalweb_field(q.body.data(), q.body.size(), "name", name, sizeof name)) name[0] = '\0';
    if (!portalweb_field(q.body.data(), q.body.size(), "url", url, sizeof url)) url[0] = '\0';
    const std::string n = station_trim(name), u = station_trim(url);
    if (u.empty()) return say(false, "That needs a stream address.");
    if (!station_url_writable(u.c_str())) {
        return say(false, "That is not a usable stream address. It has to start with http:// or https:// and be one unbroken address.");
    }
    if (!station_name_ok(n.c_str())) return say(false, "That name cannot be used. Names are up to 63 characters and cannot start with a #.");
    std::snprintf(s.name, sizeof s.name, "%s", n.c_str());
    std::snprintf(s.url, sizeof s.url, "%s", u.c_str());
    if (!app::keep_station(s)) {
        return say(false, "The station could not be saved. The card may be full, absent, or write-protected, or the list may already be full.");
    }
    return say(true, "Station added.");
}

/* ---- the WebSocket ------------------------------------------------------ */

void Remote::said(int id, const std::string& text) {
    remote_cmd_t c;
    if (!remoteproto_parse(text.data(), text.size(), &c)) return;
    std::string path;
    if (c.path) {
        path.assign(c.path, c.path_len);
        if (c.kind == REMOTE_CMD_LS) return listing(id, path);
        path = real_path(path);
        if (path.empty()) return;
    }
    std::lock_guard<std::mutex> l(m_);
    if (c.kind == REMOTE_CMD_HELLO) {
        /* The state by the screen's thread, for the time to be right. */
        if (!wave_json_.empty()) server_.send(id, wave_json_);
        for (const auto& s : queue_json_) server_.send(id, s);
    }
    if (presses_.size() < kMaxPresses) presses_.push_back({c.kind, c.value, c.value2, path});
}

bool Remote::take(Press& p) {
    std::lock_guard<std::mutex> l(m_);
    if (presses_.empty()) return false;
    p = std::move(presses_.front());
    presses_.pop_front();
    if (p.kind == REMOTE_CMD_HELLO) fresh_ = true;
    return true;
}

void Remote::listing(int id, const std::string& shown) {
    struct Item { std::string name, label; bool folder; };
    std::vector<Item> rows;
    const std::string at = "{\"t\":\"ls\",\"path\":" + json(shown);
    bool ok = true;
    if (shown == "/" || shown == "/drive") {
        std::error_code ec;
        if (shown == "/") for (const auto& [name, dir] : roots()) if (!home().empty() && std::filesystem::is_directory(dir, ec)) rows.push_back({name.substr(1), "", true});
        const auto all = drives();
        if (shown == "/" && !all.empty()) rows.push_back({"drive", "", true});
        if (shown == "/drive") for (const auto& d : all) rows.push_back({d.name, "", true});
    } else {
        std::vector<app::Entry> all;
        const std::string dir = real_path(shown);
        ok = !dir.empty() && app::read_folder(dir, all);
        for (const auto& e : all) {
            const std::string name = e.path.substr(e.path.rfind('/') + 1);
            rows.push_back({name, name == e.name ? "" : e.name, e.folder});
        }
        if (rows.size() > kMaxRows) rows.resize(kMaxRows);
    }
    if (!ok) return server_.send(id, at + ",\"error\":\"That folder could not be opened.\"}");
    size_t i = 0;
    do {
        std::string s = at + ",\"from\":" + std::to_string(i) + ",\"total\":" + std::to_string(rows.size()) + ",\"rows\":[";
        for (bool first = true; i < rows.size() && s.size() < kFrame; i++, first = false) {
            s += (first ? "{\"n\":" : ",{\"n\":") + json(rows[i].name) + ",\"d\":" + (rows[i].folder ? "1" : "0");
            if (!rows[i].label.empty()) s += ",\"l\":" + json(rows[i].label);
            s += "}";
        }
        server_.send(id, s + "],\"done\":" + (i >= rows.size() ? "true}" : "false}"));
    } while (i < rows.size());
}

/* ---- what there is to show ---------------------------------------------- */

void Remote::publish(remote_state_t s, const std::string& cover) {
    if (state_ != State::On) return;
    if (!cover.empty()) {
        uint32_t h = 2166136261u;
        for (const char c : cover) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
        std::snprintf(s.art, sizeof s.art, "%08x", h);
    }
    s.wave = wave_gen_;

    /* remote_publish(): the page counts the position and the sleep timer
     * down itself, and is told only if it would be wrong. */
    const int64_t now = esp_timer_get_time();
    remote_state_t same = s;
    same.pos_sec = last_.pos_sec;
    same.sleep_left = last_.sleep_left;
    const auto text = [](const remote_state_t& x) {
        char b[kJson];
        return std::string(b, remoteproto_state_json(&x, b, sizeof b));
    };
    bool send = fresh_ || text(same) != text(last_);
    if (!send && !s.playing) {
        send = s.pos_sec != last_.pos_sec;
    } else if (!send) {
        const int64_t slip = int64_t{s.pos_sec} - (int64_t{last_.pos_sec} + (now - sent_us_) / 1000000);
        send = std::abs(slip) > kPosSlipSec || now - sent_us_ >= kPosEveryUs;
    }
    if (!send) return;
    fresh_ = false;
    last_ = s;
    sent_us_ = now;
    std::lock_guard<std::mutex> l(m_);
    cover_ = cover;
    cover_key_ = s.art;
    server_.send_all(text(s));
}

void Remote::publish_wave(const std::vector<uint8_t>& levels) {
    std::vector<char> b(levels.size() * 2 + 64);
    const size_t n = remoteproto_wave_json(levels.data(), static_cast<int>(levels.size()), ++wave_gen_, b.data(), b.size());
    std::lock_guard<std::mutex> l(m_);
    wave_json_.assign(b.data(), n);
    server_.send_all(wave_json_);
}

void Remote::publish_queue(int current) {
    if (state_ != State::On) return;
    playlist_lock();
    const uint32_t version = mpdq_version();
    if (version == queue_version_ && current == queue_at_) return playlist_unlock();
    const int n = mpdq_count();
    std::vector<std::string> names;
    std::vector<remote_qrow_t> rows;
    names.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; i++) {
        const std::string p = mpdq_path(i);
        names.push_back(p.substr(p.rfind('/') + 1));
        rows.push_back({mpdq_id(i), names.back().c_str()});
    }
    playlist_unlock();
    queue_version_ = version;
    queue_at_ = current;

    std::vector<std::string> frames;
    std::vector<char> b(kFrame + 1);
    int from = 0;
    do {
        int next = from;
        const size_t len = remoteproto_queue_frame(rows.data(), n, from, version, current, b.data(), b.size(), &next);
        if (!len) return;                           /* a name of 24 KB: there is none */
        frames.emplace_back(b.data(), len);
        from = next;
    } while (from < n);
    std::lock_guard<std::mutex> l(m_);
    queue_json_ = std::move(frames);
    for (const auto& s : queue_json_) server_.send_all(s);
}

} // namespace web
