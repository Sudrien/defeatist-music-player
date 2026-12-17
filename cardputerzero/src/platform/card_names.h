/*
 * card_names.h -- which of miniaudio's devices is the board's codec, a USB
 * card or Bluetooth, for the output and the recorder. From
 * lothesome-audio-analyzer's audio_capture.cpp (MIT). After miniaudio.h.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace platform {

inline std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/* ALSA's id (":1,0", "hw:1,0") or a pulse sink's name: both are the char
 * array at the start of the union. */
inline const char* id_of(const ma_device_info& d) { return d.id.alsa; }

inline bool is_codec(const ma_device_info& d) {
    return lower(d.name).find("es8389") != std::string::npos || lower(id_of(d)).find("es8389") != std::string::npos;
}

inline bool is_bluetooth(const ma_device_info& d) {
    const std::string id = lower(id_of(d));
    return id.find("bluez") != std::string::npos || id.find("bluealsa") != std::string::npos ||
           lower(d.name).find("bluetooth") != std::string::npos;
}

inline std::string card_of(const char* id) {
    int card = -1;
    if (std::sscanf(id, ":%d", &card) == 1 || std::sscanf(id, "hw:%d", &card) == 1 ||
        std::sscanf(id, "plughw:%d", &card) == 1) {
        return std::to_string(card);
    }
    if (const char* at = std::strstr(id, "CARD=")) {
        const std::string name = at + 5;
        return name.substr(0, name.find(','));
    }
    return id;
}

/* By name, or by the usbid file the kernel gives a USB card. */
inline bool is_usb(const ma_device_info& d) {
    if (lower(d.name).find("usb") != std::string::npos || lower(id_of(d)).find("usb") != std::string::npos) return true;
    const std::string card = card_of(id_of(d));
    if (card.empty() || card.find('/') != std::string::npos) return false;
    const bool number = card.find_first_not_of("0123456789") == std::string::npos;
    std::error_code ec;
    return std::filesystem::exists("/proc/asound/" + (number ? "card" + card : card) + "/usbid", ec);
}

} // namespace platform
