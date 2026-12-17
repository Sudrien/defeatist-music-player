/* wifi.h -- what the Tab5's library and server ask of its network.
 * SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stddef.h>
bool wifi_sta_ip(char *ip, size_t n);
bool wifi_ntp_synced(void);
