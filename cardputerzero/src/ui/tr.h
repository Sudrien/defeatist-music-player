/*
 * tr.h -- the screen's words in the Tab5's seven languages, by its own
 * i18n.c and markers (m5tab5/main/i18n.h). This app's are in ../../i18n,
 * and src/i18n/i18n_tab.c is made from them:
 *
 *   ../m5tab5/tools/i18n.py --src src --yml i18n --out src/i18n/i18n_tab.c extract
 *
 * then the same with compile. Include this last: _ is a macro.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

extern "C" {
#include "i18n.h"
}

namespace ui {

/* The language the system is set to: LC_ALL, LC_MESSAGES, LANG, the first
 * that is set, as ja_JP.UTF-8 or pt_BR. English if it is not one of ours. */
inline i18n_lang_t system_language() {
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* v = std::getenv(name);
        if (!v || !*v) continue;
        return i18n_from_accept_language(std::string(v, std::strcspn(v, ".@")).c_str());
    }
    return I18N_EN;
}

/* A code as i18n_lang_code() gives it, or -1: as the system. */
inline int language_of(const std::string& code) {
    for (int i = 0; i < I18N_LANG_COUNT; i++)
        if (code == i18n_lang_code(static_cast<i18n_lang_t>(i))) return i;
    return -1;
}

} // namespace ui
