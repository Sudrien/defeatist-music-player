/* SPDX-License-Identifier: MIT */
#include "http_server.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>

#include "esp_log.h"

namespace web {
namespace {

const char* TAG = "web";
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

/* src: chosen. */
constexpr auto kHello = Ms(10000);          /* a handshake, or a request once begun */
constexpr auto kIdle = Ms(20000);           /* between requests */
constexpr auto kWrite = Ms(15000);
constexpr auto kPing = Ms(25000), kSilent = Ms(70000);      /* of a WebSocket */
constexpr size_t kMaxSaid = 1024;           /* one thing from a WebSocket */
constexpr size_t kMaxQueued = 4u << 20;     /* to one that does not read */

bool token_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || std::strchr("!#$%&'*+-.^_`|~", c) != nullptr;
}

std::string lower(std::string_view s) {
    std::string t(s);
    for (char& c : t) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return t;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

/* Whether a list as "keep-alive, Upgrade" has `word`. */
bool has_word(const std::string* list, std::string_view word) {
    if (!list) return false;
    std::string_view s = *list;
    while (!s.empty()) {
        const size_t comma = s.find(',');
        if (lower(trim(s.substr(0, comma))) == word) return true;
        if (comma == std::string_view::npos) break;
        s.remove_prefix(comma + 1);
    }
    return false;
}

const char* reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 307: return "Temporary Redirect";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Content Too Large";
    case 431: return "Request Header Fields Too Large";
    case 501: return "Not Implemented";
    default:  return "Error";
    }
}

std::string head_of(const Response& r, bool keep) {
    std::string h = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\nContent-Type: " + r.type +
                    "\r\nContent-Length: " + std::to_string(r.body.size()) +
                    "\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer"
                    "\r\nContent-Security-Policy: frame-ancestors 'none'\r\nConnection: " + (keep ? "keep-alive" : "close") + "\r\n";
    for (const auto& [k, v] : r.headers) h += k + ": " + v + "\r\n";
    return h + "\r\n";
}

std::string frame(int opcode, std::string_view body) {
    std::string f(1, static_cast<char>(0x80 | opcode));
    const size_t n = body.size();
    if (n < 126) {
        f += static_cast<char>(n);
    } else if (n < 65536) {
        f += static_cast<char>(126);
        f += static_cast<char>(n >> 8);
        f += static_cast<char>(n);
    } else {
        f += static_cast<char>(127);
        for (int s = 56; s >= 0; s -= 8) f += static_cast<char>(static_cast<uint64_t>(n) >> s);
    }
    return f.append(body);
}

} // namespace

const std::string* Request::header(std::string_view name) const {
    for (const auto& [k, v] : headers) if (k == name) return &v;
    return nullptr;
}

std::string Request::cookie(std::string_view name) const {
    const std::string* all = header("cookie");
    if (!all) return "";
    std::string_view s = *all;
    while (!s.empty()) {
        const size_t end = s.find(';');
        const std::string_view one = trim(s.substr(0, end));
        if (one.size() > name.size() && one.substr(0, name.size()) == name && one[name.size()] == '=') return std::string(one.substr(name.size() + 1));
        if (end == std::string_view::npos) break;
        s.remove_prefix(end + 1);
    }
    return "";
}

std::string Request::param(std::string_view name) const {
    std::string_view s = query;
    while (!s.empty()) {
        const size_t end = s.find('&');
        const std::string_view one = s.substr(0, end);
        if (one.size() > name.size() && one.substr(0, name.size()) == name && one[name.size()] == '=') return std::string(one.substr(name.size() + 1));
        if (end == std::string_view::npos) break;
        s.remove_prefix(end + 1);
    }
    return "";
}

bool parse_head(std::string_view head, Request& out) {
    out = Request{};
    for (const char c : head) if (static_cast<unsigned char>(c) < 0x20 && c != '\r' && c != '\n' && c != '\t') return false;
    size_t end = head.find("\r\n");
    const std::string_view line = head.substr(0, end);
    const size_t a = line.find(' '), b = line.rfind(' ');
    if (a == std::string_view::npos || a == b || a == 0) return false;
    const std::string_view target = line.substr(a + 1, b - a - 1), version = line.substr(b + 1);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return false;
    if (target.empty() || target[0] != '/' || target.find_first_of(" \r\n\t#") != std::string_view::npos) return false;
    out.method = line.substr(0, a);
    if (!std::all_of(out.method.begin(), out.method.end(), token_char)) return false;
    const size_t q = target.find('?');
    out.path = target.substr(0, q);
    if (q != std::string_view::npos) out.query = target.substr(q + 1);
    while (end != std::string_view::npos) {
        head.remove_prefix(end + 2);
        end = head.find("\r\n");
        const std::string_view l = head.substr(0, end);
        const size_t colon = l.find(':');
        if (colon == std::string_view::npos || colon == 0 || l.find_first_of("\r\n") != std::string_view::npos) return false;
        const std::string name = lower(l.substr(0, colon));
        if (!std::all_of(name.begin(), name.end(), token_char)) return false;       /* also a folded line */
        /* Two of these could be read two ways. */
        if ((name == "content-length" || name == "host" || name == "origin" || name == "cookie") && out.header(name)) return false;
        out.headers.emplace_back(name, trim(l.substr(colon + 1)));
    }
    return version == "HTTP/1.0" || out.header("host");
}

/* ------------------------------------------------------------------ */

struct HttpServer::Connection {
    int fd = -1, wake = -1, id = 0;
    SSL* ssl = nullptr;
    std::array<uint8_t, 16> peer{};
    std::string in;                         /* read, and not used yet */
    std::thread thread;
    std::atomic<bool> done{false}, close{false}, socket{false};
    std::atomic<bool>* stop = nullptr;
    std::mutex m;
    std::deque<std::string> out;            /* a WebSocket's */
    size_t queued = 0;

    ~Connection() {
        if (ssl) SSL_free(ssl);
        if (fd >= 0) ::close(fd);
        if (wake >= 0) ::close(wake);
    }

    void poke() {
        const uint64_t one = 1;
        if (::write(wake, &one, sizeof one) < 0) {}
    }

    /* Until the socket can be read, or written: false when it is too late,
     * or the server stops. `woken`: or something is to be sent. */
    bool wait(short events, Clock::time_point until, bool* woken = nullptr) {
        for (;;) {
            if (*stop || close) return false;
            const auto left = std::chrono::duration_cast<Ms>(until - Clock::now()).count();
            if (left <= 0) return false;
            pollfd p[2] = {{fd, events, 0}, {wake, POLLIN, 0}};
            const int n = poll(p, 2, static_cast<int>(std::min<long long>(left, 1000)));
            if (n < 0 && errno != EINTR) return false;
            if (p[1].revents) {
                uint64_t v;
                if (::read(wake, &v, sizeof v) < 0) {}
                if (woken) {
                    *woken = true;
                    return true;
                }
            }
            if (p[0].revents) return true;
        }
    }

    /* What an SSL call that did not finish needs. */
    bool again(int r, Clock::time_point until) {
        const int e = SSL_get_error(ssl, r);
        return (e == SSL_ERROR_WANT_READ && wait(POLLIN, until)) || (e == SSL_ERROR_WANT_WRITE && wait(POLLOUT, until));
    }

    bool more(Clock::time_point until) {
        char b[4096];
        for (;;) {
            ERR_clear_error();
            const int n = SSL_read(ssl, b, sizeof b);
            if (n > 0) {
                in.append(b, static_cast<size_t>(n));
                return true;
            }
            if (!again(n, until)) return false;
        }
    }

    bool write(std::string_view s) {
        const auto until = Clock::now() + kWrite;
        while (!s.empty()) {
            ERR_clear_error();
            const int n = SSL_write(ssl, s.data(), static_cast<int>(std::min<size_t>(s.size(), 1 << 14)));
            if (n > 0) s.remove_prefix(static_cast<size_t>(n));
            else if (!again(n, until)) return false;
        }
        return true;
    }
};

HttpServer::HttpServer(Hooks hooks) : hooks_(std::move(hooks)) {}
HttpServer::~HttpServer() { stop(); }

int HttpServer::start(int port, const std::string& pem) {
    stop();
    std::signal(SIGPIPE, SIG_IGN);          /* a browser that has gone */
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return -1;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
    if (SSL_CTX_use_certificate_file(ctx, pem.c_str(), SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, pem.c_str(), SSL_FILETYPE_PEM) != 1 || SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        return -1;
    }

    /* IPv6 that takes IPv4 as well, or IPv4 where there is no other. */
    int fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    const int on = 1, off = 0;
    int r = -1;
    if (fd >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_port = htons(static_cast<uint16_t>(port));
        r = bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }
    if (r != 0 && (fd < 0 || errno == EADDRNOTAVAIL || errno == EAFNOSUPPORT)) {
        if (fd >= 0) ::close(fd);
        fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd >= 0) {
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(static_cast<uint16_t>(port));
            r = bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
        }
    }
    if (r != 0 || listen(fd, 16) != 0) {
        const int e = errno ? errno : EIO;
        if (fd >= 0) ::close(fd);
        SSL_CTX_free(ctx);
        return e;
    }
    ctx_ = ctx;
    listen_ = fd;
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    stop_ = false;
    thread_ = std::thread([this] { accept_loop(); });
    return 0;
}

void HttpServer::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    const uint64_t one = 1;
    if (::write(wake_, &one, sizeof one) < 0) {}
    thread_.join();
    std::list<std::unique_ptr<Connection>> all;
    {
        std::lock_guard<std::mutex> l(m_);
        all.swap(all_);
    }
    for (auto& c : all) c->poke();
    for (auto& c : all) c->thread.join();
    all.clear();
    ::close(listen_);
    ::close(wake_);
    listen_ = wake_ = -1;
    SSL_CTX_free(static_cast<SSL_CTX*>(ctx_));
    ctx_ = nullptr;
}

int HttpServer::port() const {
    sockaddr_in6 a{};
    socklen_t n = sizeof a;
    if (listen_ < 0 || getsockname(listen_, reinterpret_cast<sockaddr*>(&a), &n) != 0) return 0;
    return ntohs(a.sin6_port);              /* where sockaddr_in has it too */
}

void HttpServer::accept_loop() {
    while (!stop_) {
        pollfd p[2] = {{listen_, POLLIN, 0}, {wake_, POLLIN, 0}};
        poll(p, 2, 1000);
        std::list<std::unique_ptr<Connection>> over;
        size_t now;
        {
            std::lock_guard<std::mutex> l(m_);
            for (auto i = all_.begin(); i != all_.end();) {
                const auto next = std::next(i);
                if ((*i)->done) over.splice(over.end(), all_, i);
                i = next;
            }
            now = all_.size();
        }
        for (auto& c : over) c->thread.join();
        over.clear();
        if (stop_ || !(p[0].revents & POLLIN)) continue;

        sockaddr_storage a{};
        socklen_t n = sizeof a;
        const int fd = accept4(listen_, reinterpret_cast<sockaddr*>(&a), &n, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0) {
            /* Out of files, say: not in a circle. */
            if (errno != EAGAIN && errno != ECONNABORTED) std::this_thread::sleep_for(Ms(200));
            continue;
        }
        if (now >= kMaxConnections || !hooks_.peer_ok(fd)) {
            ESP_LOGW(TAG, "refused a connection: %s", now >= kMaxConnections ? "there are enough" : "from outside this network");
            ::close(fd);
            continue;
        }
        const int on = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        auto c = std::make_unique<Connection>();
        c->fd = fd;
        c->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        c->stop = &stop_;
        if (a.ss_family == AF_INET6) {
            std::memcpy(c->peer.data(), &reinterpret_cast<sockaddr_in6*>(&a)->sin6_addr, 16);
        } else {
            c->peer[10] = c->peer[11] = 0xff;
            std::memcpy(c->peer.data() + 12, &reinterpret_cast<sockaddr_in*>(&a)->sin_addr, 4);
        }
        std::lock_guard<std::mutex> l(m_);
        c->id = next_id_++;
        all_.push_back(std::move(c));
        Connection& it = *all_.back();
        it.thread = std::thread([this, &it] {
            serve(it);
            shutdown(it.fd, SHUT_RDWR);
            it.done = true;
        });
    }
}

/* Plain HTTP at the TLS port: told where to go, and nothing else. */
static void send_to_https(int fd, const std::function<bool(Clock::time_point)>& readable) {
    std::string in;
    const auto until = Clock::now() + kHello;
    while (in.find("\r\n\r\n") == std::string::npos) {
        char b[1024];
        if (in.size() > kMaxHead || !readable(until)) return;
        const ssize_t n = recv(fd, b, sizeof b, 0);
        if (n <= 0) return;
        in.append(b, static_cast<size_t>(n));
    }
    Request r;
    const bool ok = parse_head(std::string_view(in).substr(0, in.find("\r\n\r\n")), r);
    const std::string* host = ok ? r.header("host") : nullptr;
    Response to;
    to.type = "text/plain";
    to.status = 400;
    if (host && !host->empty() && host->find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") == std::string::npos) {
        to.status = 307;
        to.headers.emplace_back("Location", "https://" + *host + "/");
    }
    const std::string out = head_of(to, false);
    if (::send(fd, out.data(), out.size(), MSG_NOSIGNAL) < 0) {}
}

void HttpServer::serve(Connection& c) {
    if (c.wake < 0 || !c.wait(POLLIN, Clock::now() + kHello)) return;
    char first = 0;
    if (recv(c.fd, &first, 1, MSG_PEEK) != 1) return;
    if (first >= 'A' && first <= 'Z') {
        send_to_https(c.fd, [&c](Clock::time_point until) { return c.wait(POLLIN, until); });
        return;
    }
    c.ssl = SSL_new(static_cast<SSL_CTX*>(ctx_));
    if (!c.ssl || SSL_set_fd(c.ssl, c.fd) != 1) return;
    for (const auto until = Clock::now() + kHello;;) {
        ERR_clear_error();
        const int r = SSL_accept(c.ssl);
        if (r == 1) break;
        if (!c.again(r, until)) return;
    }

    for (;;) {
        /* A request may begin when it likes; once it has, it has to come. */
        if (c.in.empty() && !c.more(Clock::now() + kIdle)) return;
        const auto until = Clock::now() + kHello;
        size_t end;
        const auto refuse = [&c](int status) {
            Response r;
            r.status = status;
            c.write(head_of(r, false));
        };
        while ((end = c.in.find("\r\n\r\n")) == std::string::npos) {
            if (c.in.size() > kMaxHead) return refuse(431);
            if (!c.more(until)) return;
        }
        if (end > kMaxHead) return refuse(431);
        Request q;
        if (!parse_head(std::string_view(c.in).substr(0, end), q)) return refuse(400);
        c.in.erase(0, end + 4);
        q.peer = c.peer;
        if (q.header("transfer-encoding")) return refuse(501);
        if (q.method != "GET" && q.method != "POST") return refuse(405);
        if (const std::string* n = q.header("content-length")) {
            if (n->empty() || n->size() > 9 || n->find_first_not_of("0123456789") != std::string::npos) return refuse(400);
            const size_t size = std::stoul(*n);
            if (size > kMaxBody) return refuse(413);
            while (c.in.size() < size) if (!c.more(until)) return;
            q.body = c.in.substr(0, size);
            c.in.erase(0, size);
        }

        if (q.path == "/ws" && q.method == "GET" && q.body.empty() && has_word(q.header("connection"), "upgrade") &&
            has_word(q.header("upgrade"), "websocket")) {
            const std::string* key = q.header("sec-websocket-key");
            const std::string* version = q.header("sec-websocket-version");
            if (!key || key->size() != 24 || !version || *version != "13") return refuse(400);
            if (!hooks_.may_open(q)) return refuse(403);
            unsigned char hash[EVP_MAX_MD_SIZE], text[64];
            unsigned n = 0;
            const std::string whole = *key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
            if (EVP_Digest(whole.data(), whole.size(), hash, &n, EVP_sha1(), nullptr) != 1) return;
            EVP_EncodeBlock(text, hash, static_cast<int>(n));
            if (!c.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                         std::string(reinterpret_cast<char*>(text)) + "\r\n\r\n")) return;
            c.socket = true;
            serve_socket(c);
            c.socket = false;
            return;
        }

        const bool keep = !has_word(q.header("connection"), "close");
        const Response r = hooks_.request(q);
        if (!c.write(head_of(r, keep) + r.body) || !keep) {
            SSL_shutdown(c.ssl);
            return;
        }
    }
}

void HttpServer::serve_socket(Connection& c) {
    auto heard = Clock::now(), pinged = heard;
    for (;;) {
        /* Everything that has come. */
        while (c.in.size() >= 2) {
            const auto at = [&c](size_t i) { return static_cast<unsigned char>(c.in[i]); };
            const int op = at(0) & 15;
            size_t n = at(1) & 127, head = 2;
            /* Whole, from a browser (masked), with nothing unknown set. */
            if ((at(0) & 0xF0) != 0x80 || !(at(1) & 128) || n == 127) return;
            if (n == 126) {
                if (c.in.size() < 4) break;
                n = static_cast<size_t>(at(2) << 8 | at(3));
                head = 4;
            }
            if (n > kMaxSaid || (op >= 8 && n > 125)) return;
            if (c.in.size() < head + 4 + n) break;
            std::string body(n, '\0');
            for (size_t i = 0; i < n; i++) body[i] = static_cast<char>(at(head + 4 + i) ^ at(head + i % 4));
            c.in.erase(0, head + 4 + n);
            if (op == 1) hooks_.said(c.id, body);
            else if (op == 8) { c.write(frame(8, std::string_view(body).substr(0, 2))); return; }
            else if (op == 9) { if (!c.write(frame(10, body))) return; }
            else if (op != 10) return;
        }
        for (;;) {
            std::string s;
            {
                std::lock_guard<std::mutex> l(c.m);
                if (c.out.empty()) break;
                s = std::move(c.out.front());
                c.out.pop_front();
                c.queued -= s.size();
            }
            if (!c.write(frame(1, s))) return;
        }
        const auto now = Clock::now();
        if (now - heard > kSilent) return;
        if (now - pinged > kPing) {
            pinged = now;
            if (!c.write(frame(9, ""))) return;
        }
        if (!SSL_pending(c.ssl)) {
            bool woken = false;
            if (!c.wait(POLLIN, now + Ms(5000), &woken)) {
                if (*c.stop || c.close) {
                    c.close = false;        /* so that this can be written */
                    if (!*c.stop) c.write(frame(8, std::string_view("\x03\xe8", 2)));
                    return;
                }
                continue;
            }
            if (woken) continue;
        }
        char b[4096];
        ERR_clear_error();
        const int n = SSL_read(c.ssl, b, sizeof b);
        if (n > 0) {
            heard = Clock::now();
            c.in.append(b, static_cast<size_t>(n));
        } else if (const int e = SSL_get_error(c.ssl, n); e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
            return;
        }
    }
}

void HttpServer::send(int id, const std::string& text) {
    std::lock_guard<std::mutex> l(m_);
    for (auto& c : all_) {
        if ((id && c->id != id) || !c->socket) continue;
        {
            std::lock_guard<std::mutex> k(c->m);
            if (c->queued + text.size() > kMaxQueued) {
                c->close = true;            /* it does not read: let it come again */
            } else {
                c->out.push_back(text);
                c->queued += text.size();
            }
        }
        c->poke();
    }
}

void HttpServer::send_all(const std::string& text) { send(0, text); }

void HttpServer::close_all() {
    std::lock_guard<std::mutex> l(m_);
    for (auto& c : all_) if (c->socket) c->close = true, c->poke();
}

int HttpServer::sockets() const {
    std::lock_guard<std::mutex> l(m_);
    return static_cast<int>(std::count_if(all_.begin(), all_.end(), [](const auto& c) { return c->socket.load() && !c->done; }));
}

} // namespace web
