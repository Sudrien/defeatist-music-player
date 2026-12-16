#pragma once

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace platform {

constexpr size_t kNavKeyCount = 5;
constexpr uint32_t kSpecialKeyBase = 0x200000U;
constexpr uint32_t kKeyPrintScreen = kSpecialKeyBase | 18U;
constexpr uint32_t kKeyHelp = kSpecialKeyBase | 19U;
constexpr uint32_t kKeyBrightnessDown = kSpecialKeyBase | 20U;   /* Fn + U */
constexpr uint32_t kKeyBrightnessUp = kSpecialKeyBase | 21U;     /* Fn + I */
/* With the letter that does the same (Q W E P N A S D): a media key of a USB
 * headset or keyboard. Not the letter alone, which may be being typed. */
constexpr uint32_t kMediaKey = 0x400000U;

using KeyReleaseListener = void (*)(uint32_t key, const char* key_name, void* user_data);
using GlobalKeyListener = bool (*)(uint32_t key,
                                   const char* key_name,
                                   bool long_pressed,
                                   void* user_data);

void init_key_input(lv_display_t* display);
void attach_key_router(lv_indev_t* indev);
/* While text is typed, a key is the character on it: capitals with Shift,
 * and the blue marks with Sym. */
void set_text_entry(bool on);
void set_nav_shortcut_mode(bool enabled);
void press_nav_key(uint32_t key);
void register_nav_button(size_t index, lv_obj_t* button);
void unregister_nav_button(size_t index, lv_obj_t* button);
void set_key_release_listener(KeyReleaseListener listener, void* user_data);
void clear_key_release_listener(KeyReleaseListener listener, void* user_data);
void set_global_key_listener(GlobalKeyListener listener, void* user_data);
void clear_global_key_listener(GlobalKeyListener listener, void* user_data);
const char* describe_key(uint32_t key);

} // namespace platform
