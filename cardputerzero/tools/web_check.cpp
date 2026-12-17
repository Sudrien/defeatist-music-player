/*
 * web_check.cpp -- the page for a browser, by a client of its own: who is
 * let in, what is refused, and what a press becomes.
 *
 *     web_check <scratch folder>
 *
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include <openssl/ssl.h>

#include "esp_log.h"
#include "playlist.h"
#include "remote.h"

namespace fs = std::filesystem;
using web::Remote;

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; std::printf("FAIL %s:%d: ", __func__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

template <class F> static bool until(F f, int ms = 5000) {
    for (int i = 0; i < ms / 5; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

static int s_port;

class Client {
public:
    explicit Client(bool tls = true) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        const timeval t{10, 0};
        setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<uint16_t>(s_port));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ok = connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (!tls) return;
        static SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        ssl_ = SSL_new(ctx);
        SSL_set_fd(ssl_, fd_);
        ok = ok && SSL_connect(ssl_) == 1;
    }
    ~Client() {
        if (ssl_) SSL_free(ssl_);
        close(fd_);
    }
    void say(const std::string& s) {
        if (ssl_) SSL_write(ssl_, s.data(), static_cast<int>(s.size()));
        else if (send(fd_, s.data(), s.size(), MSG_NOSIGNAL) < 0) {}
    }
    /* False at the end. */
    bool more() {
        char b[8192];
        const long n = ssl_ ? SSL_read(ssl_, b, sizeof b) : recv(fd_, b, sizeof b, 0);
        if (n <= 0) return false;
        in.append(b, static_cast<size_t>(n));
        return true;
    }
    /* A whole answer: its head and body. "" if the connection ends. */
    std::string answer() {
        size_t end;
        while ((end = in.find("\r\n\r\n")) == std::string::npos) if (!more()) return "";
        const size_t at = in.find("Content-Length: ");
        const size_t whole = end + 4 + (at < end ? std::strtoul(in.c_str() + at + 16, nullptr, 10) : 0);
        while (in.size() < whole) if (!more()) return "";
        const std::string a = in.substr(0, whole);
        in.erase(0, whole);
        return a;
    }
    /* A WebSocket's. */
    static std::string frame(int first, const std::string& s, bool masked = true) {
        std::string f(1, static_cast<char>(first));
        const int m = masked ? 128 : 0;
        if (s.size() < 126) f += static_cast<char>(m | static_cast<int>(s.size()));
        else f += static_cast<char>(m | 126), f += static_cast<char>(s.size() >> 8), f += static_cast<char>(s.size());
        if (!masked) return f + s;
        const char key[] = {1, 2, 3, 4};
        f.append(key, 4);
        for (size_t i = 0; i < s.size(); i++) f += static_cast<char>(s[i] ^ key[i % 4]);
        return f;
    }
    bool heard(int& op, std::string& s) {
        while (in.size() < 2) if (!more()) return false;
        const auto at = [this](size_t i) { return static_cast<unsigned char>(in[i]); };
        op = at(0) & 15;
        size_t n = at(1), head = 2;
        if (n == 126) {
            while (in.size() < 4) if (!more()) return false;
            n = static_cast<size_t>(at(2) << 8 | at(3));
            head = 4;
        }
        while (in.size() < head + n) if (!more()) return false;
        s = in.substr(head, n);
        in.erase(0, head + n);
        return true;
    }
    /* The next text with `part` in it. */
    std::string text_with(const std::string& part) {
        int op;
        for (std::string s; heard(op, s);) if (op == 1 && s.find(part) != std::string::npos) return s;
        return "";
    }
    bool ok = false;
    std::string in;

private:
    int fd_ = -1;
    SSL* ssl_ = nullptr;
};

static std::string ask(const std::string& line, const std::string& headers = "", const std::string& body = "") {
    Client c;
    c.say(line + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + headers + (body.empty() ? "" : "Content-Length: " + std::to_string(body.size()) + "\r\n") + "\r\n" + body);
    return c.answer();
}
static int status(const std::string& a) { return a.size() > 12 ? std::atoi(a.c_str() + 9) : 0; }
static std::string cookie_of(const std::string& a, const std::string& name) {
    const size_t at = a.find("Set-Cookie: " + name + "=");
    if (at == std::string::npos) return "";
    const size_t v = at + 13 + name.size();
    return a.substr(v, a.find(';', v) - v);
}
static const char* kUpgrade = "Connection: keep-alive, Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";

static void heads() {
    web::Request r;
    CHECK(web::parse_head("GET /art?k=1&k2=3 HTTP/1.1\r\nHost: a\r\nCookie: x=1; dmp_ok=ab;y=2", r) && r.path == "/art" && r.param("k") == "1" &&
              r.param("k2") == "3" && r.cookie("dmp_ok") == "ab" && r.cookie("y") == "2" && r.cookie("mp_ok").empty() && r.cookie("ok").empty(), "a good one");
    for (const char* bad : {"", "GET", "GET /", "GET / HTTP/2", "GET  / HTTP/1.1\r\nHost: a", "GET x HTTP/1.1\r\nHost: a", "GET / HTTP/1.1", "GET / HTTP/1.1\r\nHost a",
                            "GET / HTTP/1.1\r\nHost: a\r\n folded", "GET / HTTP/1.1\r\nHost: a\r\nHost: b", "GET / HTTP/1.1\r\nHost : a", "GET / HTTP/1.1\r\nHost: a\nX: b",
                            "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 2", "G@T / HTTP/1.1\r\nHost: a", "GET /\x01 HTTP/1.1\r\nHost: a"}) {
        CHECK(!web::parse_head(bad, r), "taken: %s", bad);
    }
    uint32_t seed = 5;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    const std::string good = "POST /pod/dl?a=b HTTP/1.1\r\nHost: a:8443\r\nCookie: a=b; c=d\r\nContent-Length: 5\r\nOrigin: https://a:8443";
    for (int i = 0; i < 100000; i++) {
        std::string s = good;
        for (uint32_t k = next() % 4 + 1; k; k--) {
            const size_t at = next() % s.size();
            if (next() % 3) s[at] = static_cast<char>("\r\n :;=\0&?%a"[next() % 12]);
            else s.erase(at, next() % 9 + 1);
            if (s.empty()) s = " ";
        }
        if (web::parse_head(s, r)) r.cookie("c"), r.param("a");
    }
}

static void paths(const fs::path& home) {
    const std::string h = home.string();
    CHECK(Remote::real_path("/music/a b/c.mp3") == h + "/Music/a b/c.mp3", "%s", Remote::real_path("/music/a b/c.mp3").c_str());
    CHECK(Remote::real_path("/home") == h && Remote::real_path("/podcasts/x") == h + "/Podcasts/x", "home and podcasts");
    for (const char* bad : {"/", "/etc/passwd", "/music/../../etc", "/music/.hidden/a.mp3", "/home/.config/defeatist/remote.pem", "/musics", "/drive", "/drive/none/a", "/music/", "music"}) {
        CHECK(Remote::real_path(bad).empty(), "%s is %s", bad, Remote::real_path(bad).c_str());
    }
    CHECK(Remote::shown_path(h + "/Music/x.flac") == "/music/x.flac" && Remote::shown_path(h + "/x.flac") == "/home/x.flac" && Remote::shown_path("/etc/x").empty(), "shown");
}

/* A browser, from a stranger to one that is let in: its cookie. */
static std::string pairing(Remote& r) {
    std::string who, code;
    for (const char* line : {"GET /stations", "GET /art?k=1", "GET /pod?l=c", "GET /podindex", "POST /station", "POST /podindex", "GET /nothing"}) {
        CHECK(status(ask(line)) == 403, "%s: %d", line, status(ask(line)));
    }
    CHECK(status(ask("GET /ws", kUpgrade)) == 403, "a socket for a stranger");
    CHECK(status(ask("GET /")) == 200 && ask("GET /").find("Content-Encoding: gzip") != std::string::npos, "the page");
    CHECK(status(ask("POST /pair", "Origin: https://elsewhere\r\n")) == 403 && !r.asking(who, code), "another site may ask");
    CHECK(status(ask("POST /pair", "Origin: http://127.0.0.1\r\n")) == 403, "http may ask");
    CHECK(ask("GET /pair").find("\"none\"") != std::string::npos, "not asked yet");

    const std::string a = ask("POST /pair", "Origin: https://127.0.0.1\r\n");
    const std::string ticket = "Cookie: dmp_ask=" + cookie_of(a, "dmp_ask") + "\r\n";
    CHECK(a.find("\"waiting\"") != std::string::npos && a.find("Secure; HttpOnly; SameSite=Strict") != std::string::npos, "%s", a.c_str());
    CHECK(r.asking(who, code) && who == "127.0.0.1" && a.find("\"code\":\"" + code + "\"") != std::string::npos, "who: %s, %s", who.c_str(), code.c_str());
    CHECK(ask("POST /pair").find("\"busy\"") != std::string::npos, "a second meanwhile");
    CHECK(ask("GET /pair", ticket).find("\"waiting\"") != std::string::npos, "still waiting");
    r.answer(true);
    CHECK(ask("GET /pair").find("\"none\"") != std::string::npos, "the answer to another browser");
    const std::string yes = ask("GET /pair", ticket), token = cookie_of(yes, "dmp_ok");
    CHECK(yes.find("\"approved\"") != std::string::npos && token.size() == 32, "%s", yes.c_str());
    CHECK(cookie_of(ask("GET /pair", ticket), "dmp_ok").empty(), "told twice");
    CHECK(status(ask("GET /stations", "Cookie: dmp_ok=" + token + "\r\n")) == 200, "let in");
    CHECK(status(ask("GET /stations", "Cookie: dmp_ok=" + token + "\r\nOrigin: https://elsewhere\r\n")) == 403, "from another site");
    CHECK(status(ask("GET /stations", "Cookie: dmp_ok=" + token.substr(1) + "0\r\n")) == 403, "a wrong token");
    CHECK(r.allowed() == 1, "%d allowed", r.allowed());
    return "Cookie: dmp_ok=" + token + "\r\n";
}

static void requests(const std::string& cookie) {
    CHECK(status(ask("GET /wifi", cookie)) == 404, "wifi");
    CHECK(status(ask("DELETE /", cookie)) == 405, "delete");
    CHECK(status(ask("POST /station", cookie, std::string(4097, 'a'))) == 413, "a long body");
    CHECK(status(ask("POST /station", cookie + "Content-Length: -1\r\n")) == 400, "a length of -1");
    CHECK(status(ask("POST /station", cookie + "Transfer-Encoding: chunked\r\n")) == 501, "chunks");
    CHECK(status(ask("GET /" + std::string(9000, 'a'), cookie)) == 431, "a long head");
    CHECK(ask("POST /station", cookie, "name=A+%26+B&url=http%3A%2F%2Fa.b%2Fs").find("\"ok\":true") != std::string::npos, "a station");
    CHECK(ask("POST /station", cookie, "name=x&url=file%3A%2F%2F%2Fetc").find("\"ok\":false") != std::string::npos, "no station");
    CHECK(ask("GET /stations", cookie).find("[\"A & B\"]") != std::string::npos, "%s", ask("GET /stations", cookie).c_str());
    Client c;       /* two at once, on one connection */
    const std::string one = "GET /stations HTTP/1.1\r\nHost: 127.0.0.1\r\n" + cookie + "\r\n";
    c.say(one + one);
    CHECK(status(c.answer()) == 200 && status(c.answer()) == 200, "two in a row");
    Client plain(false);
    plain.say("GET /a HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(s_port) + "\r\n\r\n");
    CHECK(plain.answer().find("Location: https://127.0.0.1:" + std::to_string(s_port) + "/\r\n") != std::string::npos, "http is not sent to https");
    Client odd(false);
    odd.say("GET /a HTTP/1.1\r\nHost: a/b\"<\r\n\r\n");
    CHECK(status(odd.answer()) == 400, "an odd host");
}

static bool opened(Client& c, const std::string& cookie) {
    c.say("GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://127.0.0.1\r\n" + cookie + kUpgrade + "\r\n");
    const std::string a = c.answer();
    return status(a) == 101 && a.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos;     /* RFC 6455's example */
}

static void sockets(Remote& r, const std::string& cookie, const fs::path& home) {
    Client c;
    CHECK(opened(c, cookie), "no socket");
    const auto pressed = [&](const std::string& s) {
        c.say(Client::frame(0x81, s));
        Remote::Press p{};
        return until([&] { return r.take(p); }, 1000) ? p : Remote::Press{REMOTE_CMD_NONE, 0, 0, ""};
    };
    CHECK(pressed("hello").kind == REMOTE_CMD_HELLO, "hello");
    remote_state_t s{};
    std::snprintf(s.title, sizeof s.title, "Stairs \"\xff");
    s.playing = true;
    r.publish(s, (home / "Music/a.flac").string());
    CHECK(c.text_with("\"state\"").find("Stairs \\\"\xEF\xBF\xBD") != std::string::npos, "the state");
    r.publish_wave({0, 128, 255});
    CHECK(c.text_with("\"wave\"").find("0080ff") != std::string::npos, "the wave");
    r.publish_queue(-1);
    CHECK(c.text_with("\"t\":\"q\"").find("\"rows\":[]") != std::string::npos, "the queue");
    const auto v = pressed("vol 33"), o = pressed("open /music/b.mp3"), q = pressed("qmove 7 2");
    CHECK(v.kind == REMOTE_CMD_VOLUME && v.value == 33 && o.kind == REMOTE_CMD_OPEN && o.path == (home / "Music/b.mp3").string() &&
              q.kind == REMOTE_CMD_QMOVE && q.value == 7 && q.value2 == 2, "presses");
    for (const char* no : {"record", "vol 101", "open /sd/a.mp3", "open /home/.config/a.mp3", "open /music/../x", "", "ls"}) c.say(Client::frame(0x81, no));
    c.say(Client::frame(0x89, "are you there"));
    int op = 0;
    std::string said;
    CHECK(c.heard(op, said) && op == 10 && said == "are you there", "no pong, but %d", op);
    Remote::Press p{};
    CHECK(!r.take(p), "%d was taken", p.kind);

    c.say(Client::frame(0x81, "ls /"));
    const std::string top = c.text_with("\"ls\"");
    CHECK(top.find("\"music\"") != std::string::npos && top.find("\"home\"") != std::string::npos, "%s", top.c_str());
    c.say(Client::frame(0x81, "ls /music/many"));
    size_t rows = 0;
    for (std::string part; (part = c.text_with("\"ls\"")) != "";) {
        for (size_t i = 0; (i = part.find("{\"n\":", i)) != std::string::npos; i++) rows++;
        if (part.find("\"done\":true") != std::string::npos) break;
    }
    CHECK(rows == 700, "%zu rows", rows);
    c.say(Client::frame(0x81, "ls /home/.config"));
    CHECK(c.text_with("\"ls\"").find("\"error\"") != std::string::npos, "a hidden folder is read");

    const std::pair<const char*, std::string> bad[] = {
        {"not masked", Client::frame(0x81, "next", false)}, {"in parts", Client::frame(0x01, "ne")}, {"long", Client::frame(0x81, std::string(1025, 'a'))},
        {"reserved", Client::frame(0xC1, "next")}, {"binary", Client::frame(0x82, "next")}, {"a long ping", Client::frame(0x89, std::string(126, 'a'))},
        {"closing", Client::frame(0x88, "\x03\xe8")}};
    for (const auto& [what, bytes] : bad) {
        Client b;
        CHECK(opened(b, cookie), "%s: no socket", what);
        b.say(bytes);
        while (b.more()) {}
        CHECK(!r.take(p), "%s: taken", what);
    }
    r.forget();
    while (c.heard(op, said) && op != 8) {}
    CHECK(op == 8, "still open after it was forgotten");
    CHECK(status(ask("GET /stations", cookie)) == 403, "still let in after it was forgotten");
}

/* Anything at all, in TLS and not. */
static void noise() {
    uint32_t seed = 9;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    for (int i = 0; i < 60; i++) {
        Client c(i % 2);
        std::string s = i % 3 ? "" : "POST /pair HTTP/1.1\r\n";
        for (uint32_t n = next() % 3000; n; n--) s += static_cast<char>(next());
        c.say(s);
    }
    CHECK(until([] { return status(ask("GET /")) == 200; }), "gone after the noise");
    std::vector<std::unique_ptr<Client>> many;
    for (size_t i = 0; i < web::kMaxConnections + 10; i++) many.push_back(std::make_unique<Client>(false));
    many.clear();
    CHECK(until([] { return status(ask("GET /")) == 200; }), "gone after a crowd");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    compat_log_level = ESP_LOG_NONE;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const fs::path home = fs::absolute(argv[1]);
    fs::remove_all(home);
    fs::create_directories(home / "Music/many");
    for (int i = 0; i < 700; i++) std::ofstream(home / "Music/many" / (std::to_string(i) + std::string(60, 'n') + ".mp3")) << "x";
    setenv("HOME", home.c_str(), 1);
    unsetenv("XDG_CONFIG_HOME");
    playlist_init();

    heads();
    paths(home);
    const fs::path pem = home / ".config/defeatist/remote.pem", list = home / ".config/defeatist/browsers";
    {
        net::Downloads d;
        Remote r(d);
        r.set(true, 0);
        s_port = r.port();
        CHECK(r.state() == Remote::State::On && s_port, "not up");
        const std::string print = r.print();
        struct stat st {};
        CHECK(stat(pem.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "the key's mode is %o", st.st_mode & 0777);
        const std::string cookie = pairing(r);
        std::string kept;
        std::getline(std::ifstream(list), kept);
        CHECK(stat(list.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600 && kept.size() == 64 && cookie.find(kept) == std::string::npos, "the list");
        requests(cookie);
        r.set(false, 0);
        CHECK(!Client().ok, "still there when off");

        Remote again(d);            /* the next run */
        again.set(true, 0);
        s_port = again.port();
        CHECK(again.print() == print && again.allowed() == 1, "another certificate, or %d allowed", again.allowed());
        Remote third(d);
        third.set(true, s_port);
        CHECK(third.state() == Remote::State::PortTaken, "two at one port");
        sockets(again, cookie, home);
        noise();

        const std::string a = ask("POST /pair"), ticket = "Cookie: dmp_ask=" + cookie_of(a, "dmp_ask") + "\r\n";
        again.answer(false);
        CHECK(ask("GET /pair", ticket).find("\"denied\"") != std::string::npos && ask("POST /pair").find("\"denied\"") != std::string::npos && !again.allowed(), "let in by no");

        Client open;                /* nothing to say, as it goes */
        const auto t0 = std::chrono::steady_clock::now();
        again.set(false, 0);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2), "slow to stop");
    }
    fs::remove_all(home);
    if (s_fail) std::printf("%d FAILED\n", s_fail);
    else std::printf("all passed\n");
    return s_fail != 0;
}
