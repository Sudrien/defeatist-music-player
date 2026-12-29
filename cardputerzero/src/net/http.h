/*
 * http.h -- one GET over libcurl: what a station and the directory ask
 * for alike. http and https only, certificates checked, redirects
 * followed.
 *
 * The retry rules are the caller's. libcurl is the system's, as FFmpeg is:
 * linked, and never in our package.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace net {

struct Ask {
    std::string url;
    bool icy = false;           /* titles in the stream */
    bool packed = false;        /* gzip is welcome: for text */
    std::vector<std::string> headers = {};  /* "Range: bytes=100-" */
};

struct Reply {
    int status = 0;             /* 0: no answer */
    std::string url;            /* after the redirects */
    std::string type;           /* Content-Type */
    int metaint = 0;            /* icy-metaint */
    int64_t length = -1;        /* of this body; -1: not said */
    std::string etag, modified; /* ETag, Last-Modified */
    std::string name;           /* icy-name */
    int kbps = 0;               /* icy-br */
    std::string error;          /* libcurl's, with no answer or half of one */
    bool bad_url = false;       /* asking again will not help */
    bool whole = false;         /* the body came to its end */
};

/* An address as it may be logged: without its query, where a token is. */
inline std::string shown(const std::string& url) { return url.substr(0, url.find('?')); }

/* Blocks. `body` gets a 200's or a 206's bytes as they come, and may wait;
 * false from it ends the transfer. `cancel` does within a second. */
Reply get(const Ask& ask, const std::atomic<bool>& cancel,
          const std::function<bool(const Reply&, const uint8_t*, size_t)>& body);

/* A whole body as text; false with the reason if it is not a 200, or is
 * longer than `max`. */
bool get_text(const std::string& url, size_t max, const std::atomic<bool>& cancel, std::string& out,
              std::string& error, const std::vector<std::string>& headers = {}, int* status = nullptr);

} // namespace net
