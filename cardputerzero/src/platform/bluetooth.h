/*
 * bluetooth.h -- pairing with a car, a speaker or headphones, and having
 * them connect for music: BlueZ, over the system's D-Bus.
 *
 * A car asks twice. First to be paired, and then, by itself, for each thing
 * it has been told to use the player for: music, the phone, its buttons.
 * BlueZ lets those in if the device is Trusted, and else asks whoever is
 * its agent; with neither the car says that it could not connect. So this
 * is the agent while it runs, lets in what has been paired, and trusts what
 * was paired or connected here, which lasts.
 *
 * One thread has the connection. Nothing here moves sound: PipeWire has an
 * output for a connected device, and audio_play.cpp finds it.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace platform {

struct BtDevice {
    std::string path, name;
    bool paired = false, trusted = false, connected = false;
    bool sink = false;          /* says that it plays music */
    bool music = false;         /* connected for it */
    int rssi = -999;
};

/* What the other side wants to be told. */
struct BtPrompt {
    enum Kind { None, Confirm, Allow, Type, Show } kind = None;
    std::string name, number;
    uint32_t id = 0;
};

/* ConnectedElsewhere: bluez-alsa runs as well, may have the music, and does
 * not answer us (bluealsa.h). */
enum class BtNote { None, Connected, ConnectedElsewhere, NoAnswer, Refused, NoMusicHere, NoMusicThere, Failed };

struct BtState {
    bool here = false;          /* BlueZ, and an adapter */
    bool powered = false, findable = false, searching = false;
    bool music = false;         /* something here (PipeWire) sends music by it */
    std::string alias;          /* what others see this as */
    std::vector<BtDevice> devices;      /* paired ones first */
    std::string busy;           /* the path of one being paired or connected */
    BtPrompt prompt;
};

class Bluetooth {
public:
    Bluetooth();
    ~Bluetooth();
    Bluetooth(const Bluetooth&) = delete;
    Bluetooth& operator=(const Bluetooth&) = delete;

    BtState state() const;
    /* What came of the last thing asked, once. `detail` is BlueZ's word. */
    BtNote take_note(std::string& detail);

    void power(bool on);
    void findable(bool on);     /* for three minutes */
    void search(bool on);       /* for half a minute */
    void pair(const std::string& path);         /* and connect */
    void connect(const std::string& path);
    void disconnect(const std::string& path);
    void forget(const std::string& path);
    void answer(uint32_t id, bool yes, const std::string& text = "");

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace platform
