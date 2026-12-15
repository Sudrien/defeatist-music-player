/*
 * backlight.h -- the screen's brightness, a step at a time, for the
 * keyboard's brightness keys (Fn + U, Fn + I). The launcher does the same
 * on its own pages, but stops reading them while an app runs, and the
 * kernel only reports them.
 *
 * The file is root's. Raspberry Pi OS gives it to the video group, which
 * the default user is in: raspberrypi-sys-mods' 60-backlight.rules.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>

namespace platform {

/* src: CardputerZero/launcher (ca86b12), setup_value_policy.hpp: 10 to
 * 100 % in tens, so a step here and one there land on the same levels. */
constexpr int kBrightnessMin = 10;
constexpr int kBrightnessMax = 100;
constexpr int kBrightnessStep = 10;

/* The backlight class device's directory: the launcher's path on the
 * device; in the simulator $DEFEATIST_BACKLIGHT, or empty -- a PC's own
 * screen is left alone. */
std::string backlight_directory();

/* One step up (direction > 0) or down, from whatever is in force. The
 * percentage now set, or -1 with the reason in error. */
int step_brightness(const std::string& directory, int direction, std::string& error);

} // namespace platform
