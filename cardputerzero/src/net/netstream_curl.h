/*
 * netstream_curl.h -- what netstream_curl.cpp has besides the Tab5's
 * netstream.h, whose calls netdec.c makes.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

namespace net {

/* After a drop the new body starts at a frame of its own. netstream_read()
 * gives nothing past the end of the old one until this has been called:
 * true, once, if that is why, for netdec_reconnect(). */
bool next_body();

/* Nothing more will come: the station ended, or was given up, and the
 * ring is empty. */
bool ended();

/* Why it was given up, in English, for the log. */
std::string failure();

/* At the program's end: waits for what netstream_stop() let go of. */
void shutdown();

} // namespace net
