/* SPDX-License-Identifier: MIT */
#include "http.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <strings.h>

#include <curl/curl.h>

extern "C" {
#include "netplan.h"
#include "radiobrowser.h"
}

namespace net {
namespace {

/* src: errant-moving-map's client, which chose the first. The second is
 * netstream.c's idea of a drop: this long with not a byte. */
constexpr long kConnectSec = 20;
constexpr long kSilenceSec = 15;

struct Transfer {
    CURL* c;
    Reply r;
    const std::atomic<bool>* cancel;
    const std::function<bool(const Reply&, const uint8_t*, size_t)>* body;
};

size_t on_header(char* p, size_t size, size_t n, void* user) {
    auto* t = static_cast<Transfer*>(user);
    std::string line(p, size * n);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    /* A new answer, after a redirect: what the one before said is not its. */
    if (line.compare(0, 5, "HTTP/") == 0 || line.compare(0, 4, "ICY ") == 0) {
        t->r = {};
        return size * n;
    }
    const size_t colon = line.find(':');
    if (colon == std::string::npos) return size * n;
    const std::string k = line.substr(0, colon);
    const size_t at = line.find_first_not_of(' ', colon + 1);
    const std::string v = at == std::string::npos ? "" : line.substr(at);
    if (!strcasecmp(k.c_str(), "content-type")) t->r.type = v;
    else if (!strcasecmp(k.c_str(), "etag")) t->r.etag = v;
    else if (!strcasecmp(k.c_str(), "last-modified")) t->r.modified = v;
    else if (!strcasecmp(k.c_str(), "icy-metaint")) t->r.metaint = std::atoi(v.c_str());
    else if (!strcasecmp(k.c_str(), "icy-name")) t->r.name = v;
    else if (!strcasecmp(k.c_str(), "icy-br")) t->r.kbps = std::atoi(v.c_str());
    return size * n;
}

size_t on_body(char* p, size_t size, size_t n, void* user) {
    auto* t = static_cast<Transfer*>(user);
    if (*t->cancel) return 0;
    if (!t->r.status) {
        long status = 0;
        const char* at = nullptr;
        curl_easy_getinfo(t->c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(t->c, CURLINFO_EFFECTIVE_URL, &at);
        t->r.status = static_cast<int>(status);
        t->r.url = at ? at : "";
        curl_off_t n = -1;
        curl_easy_getinfo(t->c, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &n);
        t->r.length = n;
    }
    if (netplan_action(t->r.status) != NETPLAN_PLAY) return 0;      /* an error's page */
    return (*t->body)(t->r, reinterpret_cast<const uint8_t*>(p), size * n) ? size * n : 0;
}

int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return *static_cast<Transfer*>(user)->cancel ? 1 : 0;
}

const std::string& user_agent() {
    static const std::string ua = [] {
        char b[64];
        std::snprintf(b, sizeof b, RADIOBROWSER_UA_FMT, DEFEATIST_VERSION);
        return std::string(b) + " (CardputerZero)";
    }();
    return ua;
}

} // namespace

Reply get(const Ask& ask, const std::atomic<bool>& cancel,
          const std::function<bool(const Reply&, const uint8_t*, size_t)>& body) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    Transfer t{curl_easy_init(), {}, &cancel, &body};
    if (!t.c) {
        t.r.error = "libcurl would not start";
        return t.r;
    }
    curl_slist* headers = ask.icy ? curl_slist_append(nullptr, "Icy-MetaData: 1") : nullptr;
    for (const auto& h : ask.headers) headers = curl_slist_append(headers, h.c_str());
    /* Shoutcast's status line, which is not HTTP's. */
    curl_slist* aliases = curl_slist_append(nullptr, "ICY 200 OK");
    curl_easy_setopt(t.c, CURLOPT_URL, ask.url.c_str());
    if (ask.packed) curl_easy_setopt(t.c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(t.c, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(t.c, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(t.c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(t.c, CURLOPT_MAXREDIRS, static_cast<long>(NETPLAN_HOPS_MAX));
    curl_easy_setopt(t.c, CURLOPT_USERAGENT, user_agent().c_str());
    curl_easy_setopt(t.c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(t.c, CURLOPT_HTTP200ALIASES, aliases);
    curl_easy_setopt(t.c, CURLOPT_CONNECTTIMEOUT, kConnectSec);
    curl_easy_setopt(t.c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(t.c, CURLOPT_LOW_SPEED_TIME, kSilenceSec);
    curl_easy_setopt(t.c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(t.c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(t.c, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(t.c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(t.c, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(t.c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(t.c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(t.c, CURLOPT_XFERINFODATA, &t);
    const CURLcode rc = curl_easy_perform(t.c);

    long status = 0;
    const char* at = nullptr;
    curl_easy_getinfo(t.c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(t.c, CURLINFO_EFFECTIVE_URL, &at);
    t.r.status = static_cast<int>(status);
    t.r.url = at ? at : "";
    t.r.whole = rc == CURLE_OK;
    if (rc != CURLE_OK) t.r.error = curl_easy_strerror(rc);
    t.r.bad_url = rc == CURLE_URL_MALFORMAT || rc == CURLE_UNSUPPORTED_PROTOCOL || rc == CURLE_TOO_MANY_REDIRECTS;
    curl_easy_cleanup(t.c);
    curl_slist_free_all(headers);
    curl_slist_free_all(aliases);
    return t.r;
}

bool get_text(const std::string& url, size_t max, const std::atomic<bool>& cancel, std::string& out,
              std::string& error, const std::vector<std::string>& headers, int* status) {
    out.clear();
    bool long_one = false;
    const Reply r = get({url, false, true, headers}, cancel, [&](const Reply&, const uint8_t* p, size_t n) {
        long_one = out.size() + n > max;
        if (!long_one) out.append(reinterpret_cast<const char*>(p), n);
        return !long_one;
    });
    if (status) *status = r.status;
    if (r.whole && netplan_action(r.status) == NETPLAN_PLAY) return true;
    error = long_one ? "too long" : r.status && netplan_action(r.status) != NETPLAN_PLAY
                                        ? "HTTP " + std::to_string(r.status) : r.error;
    return false;
}

} // namespace net
