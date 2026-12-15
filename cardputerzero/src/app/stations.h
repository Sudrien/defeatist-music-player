/*
 * stations.h -- the stations kept: ~/Music/stations.m3u, the Tab5's file
 * and format (stationlist.h), which other players open too.
 *
 * Read anew each time, since it is meant to be edited; written by adding
 * an entry's lines or taking them out, and nothing else touched.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

extern "C" {
#include "stationlist.h"
}

namespace app {

std::string stations_path();
std::vector<station_t> read_stations();
bool is_kept(const std::vector<station_t>& kept, const std::string& url);
/* False if it could not be written, or there are STATIONLIST_MAX. */
bool keep_station(const station_t& s);
bool drop_station(const std::string& url);

} // namespace app
