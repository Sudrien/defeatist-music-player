#include "linux_input.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

#if !USE_DESKTOP
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <string>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>
#endif

#ifndef APP_KEY_INPUT_DEVICE
#define APP_KEY_INPUT_DEVICE ""
#endif
#ifndef APP_KEY_INPUT_DIR
#define APP_KEY_INPUT_DIR "/dev/input"
#endif

namespace platform {
namespace {

std::array<lv_obj_t*, kNavKeyCount> nav_buttons{};
uint32_t last_key = 0;
bool last_key_pressed = false;
bool nav_shortcut_mode = false;
bool text_entry = false;
#if !USE_DESKTOP
bool shift_down = false;
#endif
uint32_t pressed_key = 0;
uint32_t press_started_at = 0;
bool long_press_sent = false;
bool pressed_key_consumed = false;
lv_timer_t* long_press_timer = nullptr;
KeyReleaseListener key_release_listener = nullptr;
void* key_release_listener_user_data = nullptr;
GlobalKeyListener global_key_listener = nullptr;
void* global_key_listener_user_data = nullptr;

constexpr uint32_t kLongPressMs = 3000;   /* hold ESC to exit */
constexpr uint32_t kRepeatDelayMs = 500;
constexpr uint32_t kRepeatEveryMs = 50;   /* both the launcher's */

bool hold_repeats = false;
uint32_t repeated_at = 0;

#if !USE_DESKTOP
struct EvdevKeypad {
    int fd{-1};
    std::string name;         /* event5 */
    bool usb{false};
    bool built_in{false};     /* the board's, on I2C */
    bool gone{false};         /* unplugged: for watch_devices to delete */
    /* A key lets go as what it pressed as, though Shift, or whether text is
     * typed, may have changed in between. */
    uint16_t down_code{0};
    uint32_t down_key{0};
    lv_indev_state_t state{LV_INDEV_STATE_RELEASED};
    uint32_t key{0};
    bool router_event_pending{false};
    uint32_t router_key{0};
    bool router_pressed{false};
};

std::vector<lv_indev_t*> keypads;
int watch_fd = -1;
#endif

size_t nav_key_to_index(uint32_t key) {
    if (nav_shortcut_mode) {
        switch (key) {
            case LV_KEY_ESC:
                return 4;
            case 'z':
            case 'Z':
            case LV_KEY_LEFT:
                return 1;
            case 'c':
            case 'C':
            case LV_KEY_RIGHT:
                return 3;
            default:
                return kNavKeyCount;
        }
    }

    switch (key) {
        case '4':
        case LV_KEY_ESC:
            return 0;
        case '5':
            return 1;
        case '6':
            return 2;
        case '7':
            return 3;
        case '8':
            return 4;
        default:
            return kNavKeyCount;
    }
}

void dispatch_nav_key(uint32_t key) {
    const auto index = nav_key_to_index(key);
    if (index >= nav_buttons.size()) {
        return;
    }

    auto* button = nav_buttons[index];
    if (!button || !lv_obj_is_valid(button) || !lv_obj_has_flag(button, LV_OBJ_FLAG_CLICKABLE)) {
        return;
    }

    lv_obj_send_event(button, LV_EVENT_CLICKED, nullptr);
}

/* Held, these go on stepping: the brightness, as on the launcher's pages,
 * and a list. Not the volume, which would be at the top in half a second.
 * Where text is typed, Backspace alone. The board's keyboard sends no repeats
 * of its own (its overlay does not set keypad,autorepeat), so the timer makes
 * them, and a USB keyboard's are left out. */
bool repeats(uint32_t key) {
    if (text_entry) return key == LV_KEY_BACKSPACE;
    return key == kKeyBrightnessDown || key == kKeyBrightnessUp ||
           key == LV_KEY_UP || key == LV_KEY_DOWN || key == 'f' || key == 'x' ||
           key == 'l' || key == 'm';
}

bool emit_global_key(uint32_t key, bool long_pressed) {
    return global_key_listener &&
           global_key_listener(key, describe_key(key), long_pressed, global_key_listener_user_data);
}

void send_repeat() {
    if (!pressed_key || !hold_repeats || lv_tick_elaps(press_started_at) < kRepeatDelayMs ||
        lv_tick_elaps(repeated_at) < kRepeatEveryMs) {
        return;
    }
    /* The page may have changed under the key. */
    if (!repeats(pressed_key)) {
        hold_repeats = false;
        return;
    }
    repeated_at = lv_tick_get();
    emit_global_key(pressed_key, false);
}

void long_press_timer_cb(lv_timer_t*) {
    send_repeat();
    if (!pressed_key || long_press_sent || lv_tick_elaps(press_started_at) < kLongPressMs) {
        return;
    }

    long_press_sent = true;
    if (emit_global_key(pressed_key, true)) {
        pressed_key_consumed = true;
    }
}

void ensure_long_press_timer() {
    if (!long_press_timer) {
        long_press_timer = lv_timer_create(long_press_timer_cb, 25, nullptr);
    }
    if (long_press_timer) {
        lv_timer_resume(long_press_timer);
        lv_timer_reset(long_press_timer);
    }
}

void route_key_state(uint32_t key, bool pressed) {
    const bool new_hold = pressed && (!last_key_pressed || pressed_key != key);
    if (new_hold) {
        pressed_key = key;
        press_started_at = lv_tick_get();
        long_press_sent = false;
        hold_repeats = repeats(key);
        repeated_at = press_started_at;
        pressed_key_consumed = emit_global_key(key, false);
        ensure_long_press_timer();
        if (!pressed_key_consumed) {
            dispatch_nav_key(key);
        }
    }
    else if (!pressed && last_key_pressed && pressed_key == key) {
        if (key_release_listener) {
            key_release_listener(key, describe_key(key), key_release_listener_user_data);
        }
        pressed_key = 0;
        pressed_key_consumed = false;
        if (long_press_timer) {
            lv_timer_pause(long_press_timer);
        }
    }

    last_key = key;
    last_key_pressed = pressed;
}

void key_event_cb(lv_event_t* event) {
    LV_UNUSED(event);

    auto* indev = lv_indev_active();
    if (!indev) {
        return;
    }

#if !USE_DESKTOP
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    if (keypad) {
        // LVGL emits LV_EVENT_KEY on every poll, even when evdev had no new event.
        if (!keypad->router_event_pending) {
            return;
        }

        keypad->router_event_pending = false;
        const auto key = keypad->router_key;
        const bool pressed = keypad->router_pressed;

        route_key_state(key, pressed);
        return;
    }
#endif

    const auto key = lv_indev_get_key(indev);
    const bool pressed = lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;

    route_key_state(key, pressed);
}

#if !USE_DESKTOP
/* The blue marks. With Sym the board's keyboard sends codes borrowed from
 * other keys, 39 (a US keyboard's ;) for #, and no Shift; the marks are in
 * the order of the keys. They are M5Stack's: tca8418_m5stack.dts has the
 * codes and tca8418_keypad_m5stack_keymap.map what they stand for
 * (m5stack/m5stack-linux-dtoverlays). None is a code the keyboard sends
 * without Sym. 0 for any other. */
uint32_t sym_key(uint16_t code) {
    static const struct { uint8_t code; char c; } kMarks[] = {
        {26, '!'}, {27, '@'}, {39, '#'}, {40, '$'}, {41, '%'}, {43, '^'}, {51, '&'}, {52, '*'}, {53, '('}, {94, ')'},
        {55, '~'}, {69, '`'}, {70, '_'}, {71, '-'}, {72, '+'}, {73, '='}, {74, '['}, {75, ']'}, {76, '{'}, {77, '}'},
        {79, ';'}, {80, ':'}, {81, '\''}, {82, '"'}, {83, '<'}, {85, '>'}, {86, '\\'}, {89, '|'},
        {90, ','}, {91, '.'}, {92, '/'}, {93, '?'},
    };
    for (const auto& k : kMarks) {
        if (k.code == code) return static_cast<uint32_t>(k.c);
    }
    return 0;
}

/* The character a key types, on a US keyboard, which the board's is but for
 * Sym. */
uint32_t text_key(uint16_t code, bool shift) {
    static const struct { uint16_t code; char plain, shifted; } kKeys[] = {
        {KEY_A, 'a', 'A'}, {KEY_B, 'b', 'B'}, {KEY_C, 'c', 'C'}, {KEY_D, 'd', 'D'}, {KEY_E, 'e', 'E'},
        {KEY_F, 'f', 'F'}, {KEY_G, 'g', 'G'}, {KEY_H, 'h', 'H'}, {KEY_I, 'i', 'I'}, {KEY_J, 'j', 'J'},
        {KEY_K, 'k', 'K'}, {KEY_L, 'l', 'L'}, {KEY_M, 'm', 'M'}, {KEY_N, 'n', 'N'}, {KEY_O, 'o', 'O'},
        {KEY_P, 'p', 'P'}, {KEY_Q, 'q', 'Q'}, {KEY_R, 'r', 'R'}, {KEY_S, 's', 'S'}, {KEY_T, 't', 'T'},
        {KEY_U, 'u', 'U'}, {KEY_V, 'v', 'V'}, {KEY_W, 'w', 'W'}, {KEY_X, 'x', 'X'}, {KEY_Y, 'y', 'Y'},
        {KEY_Z, 'z', 'Z'}, {KEY_1, '1', '!'}, {KEY_2, '2', '@'}, {KEY_3, '3', '#'}, {KEY_4, '4', '$'},
        {KEY_5, '5', '%'}, {KEY_6, '6', '^'}, {KEY_7, '7', '&'}, {KEY_8, '8', '*'}, {KEY_9, '9', '('},
        {KEY_0, '0', ')'}, {KEY_MINUS, '-', '_'}, {KEY_EQUAL, '=', '+'}, {KEY_LEFTBRACE, '[', '{'},
        {KEY_RIGHTBRACE, ']', '}'}, {KEY_SEMICOLON, ';', ':'}, {KEY_APOSTROPHE, '\'', '"'},
        {KEY_GRAVE, '`', '~'}, {KEY_BACKSLASH, '\\', '|'}, {KEY_COMMA, ',', '<'}, {KEY_DOT, '.', '>'},
        {KEY_SLASH, '/', '?'}, {KEY_SPACE, ' ', ' '},
    };
    for (const auto& k : kKeys) {
        if (k.code == code) return static_cast<uint32_t>(shift ? k.shifted : k.plain);
    }
    return 0;
}

uint32_t map_evdev_key(uint16_t code) {
    /* The download page's search: every letter (lower case; the search
     * folds case anyway) and digit, and a few marks names use. */
    static const struct { uint16_t code; char c; } kText[] = {
        {KEY_A, 'a'}, {KEY_B, 'b'}, {KEY_D, 'd'}, {KEY_E, 'e'}, {KEY_G, 'g'}, {KEY_H, 'h'},
        {KEY_I, 'i'}, {KEY_J, 'j'}, {KEY_K, 'k'}, {KEY_M, 'm'}, {KEY_N, 'n'}, {KEY_O, 'o'},
        {KEY_P, 'p'}, {KEY_Q, 'q'}, {KEY_R, 'r'}, {KEY_S, 's'}, {KEY_T, 't'}, {KEY_U, 'u'},
        {KEY_V, 'v'}, {KEY_W, 'w'}, {KEY_X, 'x'}, {KEY_Y, 'y'},
        {KEY_0, '0'}, {KEY_1, '1'}, {KEY_2, '2'}, {KEY_3, '3'}, {KEY_9, '9'},
        {KEY_SPACE, ' '}, {KEY_MINUS, '-'}, {KEY_APOSTROPHE, '\''},
    };
    for (const auto& t : kText) {
        if (t.code == code) {
            return static_cast<uint32_t>(t.c);
        }
    }
    switch (code) {
        case KEY_DELETE:
            return LV_KEY_DEL;
        case KEY_TAB:
            return LV_KEY_NEXT;
        case KEY_BACKSPACE:
            return LV_KEY_BACKSPACE;
        case KEY_ESC:
            return LV_KEY_ESC;
        case KEY_LEFT:
            return LV_KEY_LEFT;
        case KEY_RIGHT:
            return LV_KEY_RIGHT;
        case KEY_Z:
            return 'z';
        case KEY_C:
            return 'c';
        /* The map: arrows, the Cardputer's ; . , / arrows, recentre,
         * labels, full screen. */
        case KEY_UP:
            return LV_KEY_UP;
        case KEY_DOWN:
            return LV_KEY_DOWN;
        case KEY_SEMICOLON:
            return ';';
        case KEY_DOT:
            return '.';
        case KEY_COMMA:
            return ',';
        case KEY_SLASH:
            return '/';
        case KEY_ENTER:
            return LV_KEY_ENTER;
        case KEY_L:
            return 'l';
        case KEY_F:
            return 'f';
        case KEY_4:
            return '4';
        case KEY_5:
            return '5';
        case KEY_6:
            return '6';
        case KEY_7:
            return '7';
        case KEY_8:
            return '8';
        /* Fn and a key the keyboard prints a player's mark on is that key.
         * Which of two codes the keyboard sends for a mark is not known
         * here, so both are taken; mute and the volume are the launcher's. */
        case KEY_PLAYPAUSE:
        case KEY_PLAY:
        case KEY_PAUSE:
            return 'q';
        case KEY_REWIND:
        case KEY_PREVIOUSSONG:
            return 'w';
        case KEY_FASTFORWARD:
        case KEY_NEXTSONG:
            return 'e';
        case KEY_MUTE:
            return 'a';
        case KEY_VOLUMEDOWN:
            return 's';
        case KEY_VOLUMEUP:
            return 'd';
        case KEY_PAGEUP:
            return 'l';
        case KEY_PAGEDOWN:
            return 'm';
        case KEY_SYSRQ:
            return kKeyPrintScreen;
        case KEY_HELP:
            return kKeyHelp;
        case KEY_BRIGHTNESSDOWN:
            return kKeyBrightnessDown;
        case KEY_BRIGHTNESSUP:
            return kKeyBrightnessUp;
        default:
            return 0;
    }
}

/* A USB headset's or keyboard's media keys, as the Tab5 has them: next is the
 * next track, not the 10 s that Fn and E is here. 0 for any other key. */
uint32_t map_usb_media_key(uint16_t code) {
    switch (code) {
        case KEY_PLAYPAUSE:
        case KEY_PLAY:
        case KEY_PAUSE:
        case KEY_STOPCD:
            return kMediaKey | 'q';
        case KEY_NEXTSONG:
            return kMediaKey | 'n';
        case KEY_PREVIOUSSONG:
            return kMediaKey | 'p';
        case KEY_REWIND:
            return kMediaKey | 'w';
        case KEY_FASTFORWARD:
            return kMediaKey | 'e';
        case KEY_MUTE:
            return kMediaKey | 'a';
        case KEY_VOLUMEDOWN:
            return kMediaKey | 's';
        case KEY_VOLUMEUP:
            return kMediaKey | 'd';
        default:
            return 0;
    }
}

uint16_t bus_of(int fd) {
    input_id id{};
    return ioctl(fd, EVIOCGID, &id) >= 0 ? id.bustype : 0;
}

bool has_our_keys(int fd, bool usb) {
    unsigned long key_bits[(KEY_MAX / (sizeof(unsigned long) * 8)) + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
        return false;
    }

    auto has_key = [&](int code) {
        const auto bits_per_word = static_cast<int>(sizeof(unsigned long) * 8);
        return (key_bits[code / bits_per_word] & (1UL << (code % bits_per_word))) != 0;
    };

    for (int code = 0; usb && code < KEY_MAX; code++) {
        if (map_usb_media_key(static_cast<uint16_t>(code)) && has_key(code)) return true;
    }
    return has_key(KEY_ESC) || has_key(KEY_LEFT) || has_key(KEY_RIGHT) || has_key(KEY_Z) ||
           has_key(KEY_C) || has_key(KEY_4) || has_key(KEY_5) || has_key(KEY_6) ||
           has_key(KEY_7) || has_key(KEY_8) || has_key(KEY_SYSRQ) || has_key(KEY_HELP) ||
           has_key(KEY_UP) || has_key(KEY_DOWN) || has_key(KEY_ENTER);
}

void evdev_read_cb(lv_indev_t* indev, lv_indev_data_t* data) {
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    data->continue_reading = false;
    if (!keypad) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    input_event input{};
    ssize_t got;
    while ((got = read(keypad->fd, &input, sizeof(input))) == sizeof(input)) {
        if (input.type != EV_KEY || input.value == 2) {   /* a repeat: send_repeat() makes them */
            continue;
        }

        if (input.code == KEY_LEFTSHIFT || input.code == KEY_RIGHTSHIFT) {
            shift_down = input.value != 0;
            continue;
        }
        const uint32_t media = keypad->usb ? map_usb_media_key(input.code) : 0;
        const uint32_t mark = text_entry && keypad->built_in ? sym_key(input.code) : 0;
        const uint32_t text = mark ? mark : text_entry ? text_key(input.code, shift_down) : 0;
        auto key = media ? media : text ? text : map_evdev_key(input.code);
        if (input.value == 0 && input.code == keypad->down_code) {
            key = keypad->down_key;
        }
        if (!key) {
            continue;
        }
        if (input.value == 1) {
            keypad->down_code = input.code;
            keypad->down_key = key;
        }

        keypad->key = key;
        keypad->state = input.value ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        keypad->router_event_pending = true;
        keypad->router_key = key;
        keypad->router_pressed = keypad->state == LV_INDEV_STATE_PRESSED;
        data->continue_reading = true;
        break;
    }
    if (got < 0 && errno == ENODEV) {
        keypad->gone = true;
    }

    data->key = keypad->key;
    data->state = keypad->state;
}

void evdev_delete_cb(lv_event_t* event) {
    auto* indev = static_cast<lv_indev_t*>(lv_event_get_target(event));
    auto* keypad = static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
    if (!keypad) {
        return;
    }

    keypads.erase(std::remove(keypads.begin(), keypads.end(), indev), keypads.end());
    if (keypad->fd >= 0) {
        close(keypad->fd);
    }
    delete keypad;
}

lv_indev_t* create_keypad_from_fd(int fd, const char* name, uint16_t bus) {
    auto* keypad = new EvdevKeypad;
    keypad->fd = fd;
    keypad->name = name;
    keypad->usb = bus == BUS_USB;
    keypad->built_in = bus == BUS_I2C;

    auto* indev = lv_indev_create();
    if (!indev) {
        delete keypad;
        close(fd);
        return nullptr;
    }

    lv_indev_set_type(indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(indev, evdev_read_cb);
    lv_indev_set_driver_data(indev, keypad);
    lv_indev_add_event_cb(indev, evdev_delete_cb, LV_EVENT_DELETE, nullptr);
    attach_key_router(indev);
    keypads.push_back(indev);
    return indev;
}

lv_indev_t* try_create_keypad(const char* path) {
    if (!path || path[0] == '\0') {
        return nullptr;
    }

    const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        LV_LOG_WARN("failed to open input device %s: %s", path, strerror(errno));
        return nullptr;
    }

    const uint16_t bus = bus_of(fd);
    if (!has_our_keys(fd, bus == BUS_USB)) {
        close(fd);
        return nullptr;
    }

    LV_LOG_INFO("using evdev key input %s", path);
    const char* slash = std::strrchr(path, '/');
    return create_keypad_from_fd(fd, slash ? slash + 1 : path, bus);
}

EvdevKeypad* keypad_of(lv_indev_t* indev) {
    return static_cast<EvdevKeypad*>(lv_indev_get_driver_data(indev));
}

/* /dev/input/<name>, if it is an event device, not open already, and has
 * keys for us. */
void add_keypad(const char* name, lv_display_t* display) {
    if (std::strncmp(name, "event", 5) != 0) {
        return;
    }
    for (auto* indev : keypads) {
        if (keypad_of(indev)->name == name) {
            return;
        }
    }
    auto* indev = try_create_keypad((std::string(APP_KEY_INPUT_DIR "/") + name).c_str());
    if (indev) {
        lv_indev_set_display(indev, display);
    }
}

/* A key down as its device goes has no release of its own to come. */
void remove_keypad(lv_indev_t* indev) {
    shift_down = false;
    auto* keypad = keypad_of(indev);
    if (keypad->router_pressed && last_key_pressed && pressed_key == keypad->router_key) {
        route_key_state(keypad->router_key, false);
    }
    LV_LOG_INFO("input %s is gone", keypad->name.c_str());
    lv_indev_delete(indev);
}

/* What has been unplugged or plugged in. A new device is tried as it
 * appears and again when its attributes change, as udev gives the input
 * group leave to read it only after it is there. */
void watch_devices(lv_timer_t* timer) {
    const auto all = keypads;
    for (auto* indev : all) {
        if (keypad_of(indev)->gone) {
            remove_keypad(indev);
        }
    }

    alignas(inotify_event) char buffer[4096];
    ssize_t got;
    while ((got = read(watch_fd, buffer, sizeof(buffer))) > 0) {
        for (ssize_t at = 0; at < got;) {
            const auto* e = reinterpret_cast<const inotify_event*>(buffer + at);
            at += static_cast<ssize_t>(sizeof(*e) + e->len);
            if (!e->len) {
                continue;
            }
            if (!(e->mask & IN_DELETE)) {
                add_keypad(e->name, static_cast<lv_display_t*>(lv_timer_get_user_data(timer)));
                continue;
            }
            const auto it = std::find_if(keypads.begin(), keypads.end(),
                                         [&](lv_indev_t* i) { return keypad_of(i)->name == e->name; });
            if (it != keypads.end()) {
                remove_keypad(*it);
            }
        }
    }
}

void discover_keypads(lv_display_t* display) {
    const char* configured_device = APP_KEY_INPUT_DEVICE;
    if (configured_device[0] != '\0') {
        auto* indev = try_create_keypad(configured_device);
        if (indev) {
            lv_indev_set_display(indev, display);
        }
        return;
    }

    /* Before the look round, so that nothing falls between the two. */
    watch_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watch_fd >= 0 && inotify_add_watch(watch_fd, APP_KEY_INPUT_DIR, IN_CREATE | IN_ATTRIB | IN_DELETE) >= 0) {
        lv_timer_create(watch_devices, 250, display);
    }
    else {
        LV_LOG_WARN("%s is not watched: %s", APP_KEY_INPUT_DIR, strerror(errno));
    }

    auto* dir = opendir(APP_KEY_INPUT_DIR);
    if (!dir) {
        LV_LOG_WARN("failed to open %s: %s", APP_KEY_INPUT_DIR, strerror(errno));
        return;
    }

    while (auto* entry = readdir(dir)) {
        add_keypad(entry->d_name, display);
    }

    closedir(dir);
}
#endif

} // namespace

void init_key_input(lv_display_t* display) {
#if !USE_DESKTOP
    discover_keypads(display);
#else
    LV_UNUSED(display);
#endif
}

void attach_key_router(lv_indev_t* indev) {
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_KEYPAD) {
        return;
    }

    lv_indev_add_event_cb(indev, key_event_cb, LV_EVENT_KEY, nullptr);
}

void set_text_entry(bool on) {
    text_entry = on;
}

void set_nav_shortcut_mode(bool enabled) {
    nav_shortcut_mode = enabled;
}

void register_nav_button(size_t index, lv_obj_t* button) {
    if (index >= nav_buttons.size()) {
        return;
    }

    nav_buttons[index] = button;
}

void unregister_nav_button(size_t index, lv_obj_t* button) {
    if (index >= nav_buttons.size()) {
        return;
    }

    if (!button || nav_buttons[index] == button) {
        nav_buttons[index] = nullptr;
    }
}

void set_key_release_listener(KeyReleaseListener listener, void* user_data) {
    key_release_listener = listener;
    key_release_listener_user_data = user_data;
}

void clear_key_release_listener(KeyReleaseListener listener, void* user_data) {
    if (key_release_listener == listener && key_release_listener_user_data == user_data) {
        key_release_listener = nullptr;
        key_release_listener_user_data = nullptr;
    }
}

void set_global_key_listener(GlobalKeyListener listener, void* user_data) {
    global_key_listener = listener;
    global_key_listener_user_data = user_data;
}

void clear_global_key_listener(GlobalKeyListener listener, void* user_data) {
    if (global_key_listener == listener && global_key_listener_user_data == user_data) {
        global_key_listener = nullptr;
        global_key_listener_user_data = nullptr;
    }
}

const char* describe_key(uint32_t key) {
    switch (key) {
        case LV_KEY_ESC:
            return "Esc";
        case LV_KEY_LEFT:
            return "Left";
        case LV_KEY_RIGHT:
            return "Right";
        case LV_KEY_UP:
            return "Up";
        case LV_KEY_DOWN:
            return "Down";
        case LV_KEY_ENTER:
            return "Enter";
        case kKeyPrintScreen:
            return "PrintScreen";
        case kKeyHelp:
            return "Help";
        case kKeyBrightnessDown:
            return "BrightnessDown";
        case kKeyBrightnessUp:
            return "BrightnessUp";
        default:
            break;
    }

    static char buffer[24];
    if (key >= 32 && key <= 126) {
        std::snprintf(buffer, sizeof(buffer), "%c", static_cast<char>(key));
    }
    else {
        std::snprintf(buffer, sizeof(buffer), "Key_%u", key);
    }
    return buffer;
}

/* The simulator's DEFEATIST_KEYS: a key the shortcut controller left goes
 * to the nav bar, as a real key does. */
void press_nav_key(uint32_t key) {
    dispatch_nav_key(key);
}

} // namespace platform
