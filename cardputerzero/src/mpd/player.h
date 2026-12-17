/*
 * player.h -- the MPD server (mpd_side.h) as the screen has it: on or off, at
 * which port, and where.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "mpd_side.h"

namespace mpd {

class Server {
public:
    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    enum class State { Off, Starting, On, NoNetwork, Failed };
    void set(bool on, int port);
    /* Four times a second; `second`: once in one, the network and the
     * drives as well. */
    void look(bool second);
    State state() const;
    bool wanted() const { return on_; }
    int wanted_port() const { return port_; }
    std::string address() const;        /* "192.168.1.50:6600" */
    /* The folder of a drive that has gone, once; or "". */
    std::string take_gone() { return std::exchange(gone_, ""); }

private:
    bool on_ = false, up_ = false;
    int port_ = 6600, since_ = 0;
    std::string at_, drive_, gone_;
};

} // namespace mpd
