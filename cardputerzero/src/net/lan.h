/*
 * lan.h -- the player's own network: its address there, and whether the
 * other end of a connection is on it too (the Tab5's lanpeer.h).
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

namespace net {

/* On the network of the interface that it came in by. A tunnel is not one:
 * its far side is anywhere. */
bool peer_on_link(int fd);

/* "192.168.1.50", or "" on no network. */
std::string own_address();

} // namespace net
