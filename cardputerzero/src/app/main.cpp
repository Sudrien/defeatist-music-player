/*
 * main.cpp -- Defeatist on the CardputerZero: LVGL on its framebuffer, or
 * in a window on a PC, and the player behind it.
 *
 * For pictures and tests, on either: DEFEATIST_KEYS types, one key every
 * 400 ms from 1 s (\n Enter, \e Esc, \d Del, \b \B the brightness, \p a headset's
 * play, \h Esc held 1 s, \H held 3 s, \w nothing), and
 * DEFEATIST_SHOT_MS=5000 takes a screenshot then, and ends.
 *
 * SPDX-License-Identifier: MIT
 */
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "lvgl.h"
#include "src/libs/freetype/lv_freetype.h"
#if USE_DESKTOP
#include "src/drivers/sdl/lv_sdl_keyboard.h"
#include "src/drivers/sdl/lv_sdl_window.h"
#else
#include "src/drivers/display/fb/lv_linux_fbdev.h"
#endif

#include "audio_play.h"
#include "audio_record.h"
#include "esp_log.h"
#include "linux_input.h"
#include "measure.h"
#include "player_engine.h"
#include "screenshot_service.h"
#include "settings.h"
#include "shell.h"

namespace {

const char* TAG = "app";
volatile sig_atomic_t s_stop;

lv_display_t* open_display() {
#if USE_DESKTOP
    lv_display_t* d = lv_sdl_window_create(320, 170);
    if (!d) return nullptr;
    lv_sdl_window_set_title(d, "Defeatist");
    lv_group_t* g = lv_group_create();
    lv_group_set_default(g);
    lv_indev_t* k = lv_sdl_keyboard_create();
    lv_indev_set_group(k, g);
    platform::attach_key_router(k);
    return d;
#else
    lv_display_t* d = lv_linux_fbdev_create();
    if (!d || lv_linux_fbdev_set_file(d, "/dev/fb0") != LV_RESULT_OK) return nullptr;
    platform::init_key_input(d);
    return d;
#endif
}

uint32_t scripted(const std::string& keys, size_t& at) {
    const char c = keys[at++];
    if (c != '\\' || at >= keys.size()) return static_cast<unsigned char>(c);
    switch (keys[at++]) {
    case 'n': return LV_KEY_ENTER;
    case 'e': return LV_KEY_ESC;
    case 'd': return LV_KEY_DEL;
    case 'b': return platform::kKeyBrightnessDown;
    case 'B': return platform::kKeyBrightnessUp;
    case 'p': return platform::kMediaKey | 'q';
    default:  return 0;
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--version") {
        std::printf("defeatist %s\n", DEFEATIST_VERSION);
        return 0;
    }
    if (argc > 2 && std::string(argv[1]) == "--measure") return app::measure_main(argv[2]);
    compat_log_level = ESP_LOG_INFO;
    if (const char* l = std::getenv("DEFEATIST_LOG")) compat_log_level = static_cast<esp_log_level_t>(std::atoi(l));
    struct sigaction sa {};
    sa.sa_handler = [](int) { s_stop = 1; };
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    lv_init();
    if (!open_display()) {
        ESP_LOGE(TAG, "no display");
        return 1;
    }
    app::Settings settings;
    settings.load();

    engine::PlayerEngine engine;
    platform::AudioPlay output(engine);
    platform::AudioRecord record;
    ui::Shell shell(engine, output, record, settings);
    platform::set_global_key_listener([](uint32_t k, const char*, bool held, void* u) {
        static_cast<ui::Shell*>(u)->key(k, held);
        return true;
    }, &shell);
    platform::set_key_release_listener([](uint32_t k, const char*, void* u) {
        static_cast<ui::Shell*>(u)->released(k);
    }, &shell);

    const std::string keys = std::getenv("DEFEATIST_KEYS") ? std::getenv("DEFEATIST_KEYS") : "";
    const char* shot = std::getenv("DEFEATIST_SHOT_MS");
    size_t at = 0;
    const uint32_t t0 = lv_tick_get();
    uint32_t next_key = 1000, next_look = 2000, holding = 0;

    /* A change of settings is written 2 s or so after it, not at each
     * step of the volume. */
    const auto keep = [&] {
        app::Settings now = settings;
        shell.collect(now);
        if (now.volume == settings.volume && now.order == settings.order && now.replaygain == settings.replaygain && now.folder == settings.folder &&
            now.track == settings.track && now.language == settings.language &&
            now.remote == settings.remote && now.remote_port == settings.remote_port &&
            now.fx == settings.fx && now.spin == settings.spin &&
            now.crossfade == settings.crossfade && now.crossfade_album == settings.crossfade_album &&
            now.hotspot == settings.hotspot && now.hotspot_password == settings.hotspot_password && now.mpd == settings.mpd && now.mpd_port == settings.mpd_port &&
            now.station == settings.station && now.station_name == settings.station_name) return;
        settings = now;
        if (!settings.save()) ESP_LOGW(TAG, "%s cannot be written", app::Settings::path().c_str());
    };

    while (!s_stop && !shell.quitting()) {
        const uint32_t wait = lv_timer_handler();
        const uint32_t t = lv_tick_elaps(t0);
        if (at < keys.size() && t >= next_key) {
            const uint32_t hold = keys.compare(at, 2, "\\h") == 0 ? 1000 : keys.compare(at, 2, "\\H") == 0 ? 3000 : 0;
            if (holding) {
                if (holding == 3000) shell.key(LV_KEY_ESC, true);
                shell.released(LV_KEY_ESC);
                holding = 0;
                at += 2;
                next_key = t + 400;
            } else if (hold) {
                shell.key(LV_KEY_ESC, false);
                holding = hold;
                next_key = t + hold;
            } else {
                if (const uint32_t k = scripted(keys, at)) {
                    shell.key(k, false);
                    shell.released(k);
                }
                next_key = t + 400;
            }
        }
        if (t >= next_look) {
            keep();
            next_look = t + 2000;
        }
        if (shot && t >= static_cast<uint32_t>(std::atoi(shot))) {
            const auto r = platform::screenshot::capture_active_screen();
            ESP_LOGI(TAG, "screenshot: %s", r.success ? r.path.c_str() : r.error.c_str());
            break;
        }
        lv_delay_ms(wait < 5 ? 5 : wait > 20 ? 20 : wait);
    }
    keep();
    platform::set_global_key_listener(nullptr, nullptr);
    platform::set_key_release_listener(nullptr, nullptr);
    return 0;
}
