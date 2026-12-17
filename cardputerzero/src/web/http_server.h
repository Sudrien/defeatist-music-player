/*
 * http_server.h -- HTTPS and WebSockets for a page or two, over the system's
 * OpenSSL. No more of HTTP than the remote needs: GET and POST, a body of a
 * known and small length, no chunks, and one WebSocket address. What is not
 * exactly that is refused and the connection closed.
 *
 * A thread for each connection, kMaxConnections at most, and a time limit on
 * every wait. Plain HTTP that comes to the port is sent to https://.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace web {

constexpr size_t kMaxHead = 8192, kMaxBody = 4096, kMaxConnections = 20;

struct Request {
    std::string method, path, query, body;
    std::vector<std::pair<std::string, std::string>> headers;       /* names in lower case */
    std::array<uint8_t, 16> peer{};         /* an IPv4 one mapped */

    const std::string* header(std::string_view name) const;
    std::string cookie(std::string_view name) const;
    std::string param(std::string_view name) const;         /* of the query, as it is written */
};

/* A request's head, without the empty line after it. False: not one. */
bool parse_head(std::string_view head, Request& out);

struct Response {
    int status = 200;
    std::string type = "application/json", body;
    std::vector<std::pair<std::string, std::string>> headers;
};

class HttpServer {
public:
    struct Hooks {
        /* Asked of a connection before anything is read from it. */
        std::function<bool(int fd)> peer_ok;
        std::function<Response(const Request&)> request;
        /* GET /ws asking for a WebSocket; then each thing it says. */
        std::function<bool(const Request&)> may_open;
        std::function<void(int id, const std::string&)> said;
    };
    explicit HttpServer(Hooks hooks);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /* 0, or what errno says is in the way of `port`; -1 for the key's file. */
    int start(int port, const std::string& pem);
    void stop();
    bool running() const { return listen_ >= 0; }
    int port() const;                               /* the one it has: for a test's 0 */

    void send(int id, const std::string& text);     /* to one WebSocket */
    void send_all(const std::string& text);
    void close_all();                               /* the WebSockets */
    int sockets() const;

private:
    struct Connection;
    void accept_loop();
    void serve(Connection& c);
    void serve_socket(Connection& c);

    Hooks hooks_;
    void* ctx_ = nullptr;                           /* SSL_CTX */
    int listen_ = -1, wake_ = -1;
    std::atomic<bool> stop_{false};
    mutable std::mutex m_;
    std::list<std::unique_ptr<Connection>> all_;
    int next_id_ = 1;
    std::thread thread_;
};

/* The certificate and its key, in one file that only its owner reads: made
 * if it is not there, or is at its end. `print` is the first 8 bytes of its
 * SHA-256, as browsers write it. */
bool certificate(const std::string& path, std::string& print);

/* 16 bytes nobody can guess, and SHA-256. False: there are none to be had. */
bool random_bytes(uint8_t* out, size_t n);
bool sha256(const void* in, size_t n, uint8_t out[32]);

} // namespace web
