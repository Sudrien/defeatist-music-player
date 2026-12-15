/*
 * check_server.h -- radio_check's and podcast_check's web server, on
 * 127.0.0.1: a path, and what it does with the socket.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using Handler = std::function<void(int fd, const std::string& request, int nth)>;

inline bool say(int fd, const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const ssize_t n = send(fd, s.data() + i, s.size() - i, MSG_NOSIGNAL);
        if (n <= 0) return false;
        i += static_cast<size_t>(n);
    }
    return true;
}

class Server {
public:
    Server() {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t n = sizeof a;
        if (bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(fd_, 16) ||
            getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &n)) { std::perror("server"); std::exit(1); }
        base = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port));
        std::thread([this] {
            for (int c; (c = accept(fd_, nullptr, nullptr)) >= 0;) std::thread([this, c] { serve(c); close(c); }).detach();
        }).detach();
    }
    void on(const std::string& path, Handler h) { std::lock_guard<std::mutex> l(m_); on_[path] = std::move(h); }
    int asked(const std::string& path) { std::lock_guard<std::mutex> l(m_); return count_[path]; }
    std::string base;

private:
    void serve(int c) {
        std::string q;
        char b[2048];
        while (q.find("\r\n\r\n") == std::string::npos) {
            const ssize_t n = recv(c, b, sizeof b, 0);
            if (n <= 0) return;
            q.append(b, static_cast<size_t>(n));
        }
        const std::string path = q.substr(4, q.find(' ', 4) - 4);
        Handler h;
        int nth;
        { std::lock_guard<std::mutex> l(m_); h = on_[path]; nth = count_[path]++; }
        if (h) h(c, q, nth);
        else say(c, "HTTP/1.0 404 Not Found\r\n\r\nno");
    }
    int fd_;
    std::mutex m_;
    std::map<std::string, Handler> on_;
    std::map<std::string, int> count_;
};

inline std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    if (s.str().empty()) { std::printf("%s is missing\n", p.c_str()); std::exit(1); }
    return s.str();
}
