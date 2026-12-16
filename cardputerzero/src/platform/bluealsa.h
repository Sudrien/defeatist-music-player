/*
 * bluealsa.h -- bluez-alsa, where a system has it beside PipeWire, or
 * instead.
 *
 * Both offer BlueZ a place to send music from, and a car or a speaker takes
 * one of the two, whichever it sees first. What bluez-alsa got PipeWire has
 * not, and the other way round, so the one that has it is asked for and
 * played to, with the ALSA plugin that comes with it. Its service is the
 * system's and is left as it is.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

struct sd_bus;

namespace platform {

enum class BlueAlsa { Absent, Denied, Here };

/* The addresses connected to it for music. Denied: it runs, and does not
 * answer us, as with a user who is not in the group audio. */
BlueAlsa bluealsa_outputs(sd_bus* bus, std::vector<std::string>& addresses);

/* The same, with a connection of its own, kept. One thread's. */
class BlueAlsaWatch {
public:
    ~BlueAlsaWatch();
    std::vector<std::string> outputs();
private:
    sd_bus* bus_ = nullptr;
};

} // namespace platform
