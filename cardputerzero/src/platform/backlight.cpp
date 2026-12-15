/*
 * backlight.cpp -- see backlight.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include "backlight.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace platform {
namespace {

bool read_number(const std::string& path, int& value, std::string& error) {
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (!f) {
        error = path + ": " + std::strerror(errno);
        return false;
    }
    const bool ok = std::fscanf(f, "%d", &value) == 1;
    std::fclose(f);
    if (!ok) {
        error = path + ": not a number";
    }
    return ok;
}

bool write_number(const std::string& path, int value, std::string& error) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        error = path + ": " + std::strerror(errno);
        return false;
    }
    /* Buffered: a driver's refusal comes back from fclose(). */
    const bool printed = std::fprintf(f, "%d", value) > 0;
    if (std::fclose(f) != 0 || !printed) {
        error = path + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

} // namespace

std::string backlight_directory() {
#if USE_DESKTOP
    const char* directory = std::getenv("DEFEATIST_BACKLIGHT");
    return directory ? directory : "";
#else
    /* src: CardputerZero/launcher, cp0_lvgl_settings.cpp. */
    return "/sys/class/backlight/backlight";
#endif
}

int step_brightness(const std::string& directory, int direction, std::string& error) {
    if (directory.empty()) {
        error = "no backlight";
        return -1;
    }
    int raw = 0;
    int maximum = 0;
    if (!read_number(directory + "/max_brightness", maximum, error) ||
        !read_number(directory + "/brightness", raw, error)) {
        return -1;
    }
    if (maximum < 1) {
        error = directory + "/max_brightness: " + std::to_string(maximum);
        return -1;
    }
    raw = std::clamp(raw, 0, maximum);

    /* The nearest level to what is in force, then on from it -- past any
     * that a coarse backlight rounds to the value it already has. */
    const int step = direction > 0 ? kBrightnessStep : -kBrightnessStep;
    int percent = static_cast<int>((static_cast<int64_t>(raw) * 100 + maximum / 2) / maximum);
    percent = (percent + kBrightnessStep / 2) / kBrightnessStep * kBrightnessStep;
    int target = raw;
    do {
        percent = std::clamp(percent + step, kBrightnessMin, kBrightnessMax);
        target = std::max(1, static_cast<int>(static_cast<int64_t>(maximum) * percent / 100));
    } while (target == raw && percent > kBrightnessMin && percent < kBrightnessMax);

    if (target != raw && !write_number(directory + "/brightness", target, error)) {
        return -1;
    }
    return percent;
}

} // namespace platform
