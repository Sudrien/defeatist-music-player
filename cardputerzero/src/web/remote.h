/*
 * remote.h -- the player in a browser: the Tab5's page and its protocol
 * (remote.html, remoteproto.h), over http_server.h. remote.c is the model.
 *
 * Who may use it (the Tab5's 8001 and 8002): a browser on the network that
 * the player is on, from the page itself, and only once it has been allowed
 * on the player, which then keeps the SHA-256 of a token that the browser
 * has in a cookie. Nothing here can start a recording.
 *
 * The browser names files by folders of this program's making -- /music,
 * /podcasts, /home, /drive/<name> -- and reaches nothing else.
 *
 * What it asks for is taken by the screen's thread, and that thread says
 * what there is to show; everything else here is the connections'.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "http_server.h"
#include "web_pods.h"

extern "C" {
#include "approvelist.h"
#include "remoteproto.h"
}

namespace web {

class Remote {
public:
    explicit Remote(net::Downloads& downloads);
    ~Remote();

    enum class State { Off, On, PortTaken, PortNotAllowed, Failed };
    void set(bool on, int port);
    /* Once a second or so: tries again what did not start. */
    void look();
    State state() const { return state_; }
    bool wanted() const { return on_; }
    int wanted_port() const { return port_; }
    int port() const { return server_.port(); }
    /* https://192.168.1.50:8443, or "" on no network. */
    std::string address() const;
    const std::string& print() const { return print_; }     /* the certificate's */

    /* A browser that asks to be allowed: where it is, and the number that
     * it shows. */
    bool asking(std::string& who, std::string& code);
    void answer(bool yes);
    int allowed() const;
    void forget();

    /* What was pressed on the page, the first first. `path` is a real one. */
    struct Press { remote_cmd_kind_t kind; int value, value2; std::string path; };
    bool take(Press& p);
    bool take_key() { return pods_.take_key(); }

    /* What there is now: sent on if it is news. `cover` is the file whose
     * cover is shown, or "". */
    void publish(remote_state_t s, const std::string& cover);
    void publish_wave(const std::vector<uint8_t>& levels);
    void publish_queue(int current);
    uint32_t wave() const { return wave_gen_; }

    /* A file's name on the page, "" if it has none; and back. */
    static std::string shown_path(const std::string& real);
    static std::string real_path(const std::string& shown);

private:
    Response request(const Request& q);
    const char* refuse(const Request& q);           /* why, or null */
    bool browser_ok(const Request& q) const;
    Response pair(const Request& q);
    Response stations(const Request& q);
    Response art(const Request& q);
    void said(int id, const std::string& text);
    void listing(int id, const std::string& shown);
    void load_allowed();
    void save_allowed() const;

    bool on_ = false;
    int port_ = 0;
    State state_ = State::Off;
    std::string print_;
    int64_t tried_us_ = 0;

    mutable std::mutex m_;                          /* what follows */
    std::deque<Press> presses_;
    approve_list_t list_{};
    approve_pending_t pending_{};
    std::string state_json_, wave_json_, cover_, cover_key_;
    std::vector<std::string> queue_json_;

    /* The screen's thread's. */
    remote_state_t last_{};
    int64_t sent_us_ = 0;
    bool fresh_ = true;                             /* send it all */
    uint32_t wave_gen_ = 0, queue_version_ = 0;
    int queue_at_ = -2;

    WebPods pods_;
    HttpServer server_;                             /* the last: its threads use the rest */
};

} // namespace web
