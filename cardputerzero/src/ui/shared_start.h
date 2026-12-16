/*
 * shared_start.h -- how much of their start all the names in a folder
 * share, to be left out of the rows: the Tab5's find_common_prefix()
 * (browser.c, which says why each rule is as it is).
 *
 * Back to the last _ - . or space, so never inside a word or a number.
 * Nothing under 8 bytes, nor of one name alone, nor if it would leave any
 * of them with fewer than 4.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace ui {

inline size_t shared_start(const std::vector<const std::string*>& names) {
    constexpr size_t kLeast = 8, kLeft = 4;             /* MIN_PREFIX, MIN_REMAINDER */
    if (names.size() < 2) return 0;
    const std::string& first = *names.front();
    size_t n = first.size();
    for (const auto* s : names) {
        n = static_cast<size_t>(std::mismatch(first.begin(), first.begin() + static_cast<std::ptrdiff_t>(std::min(n, s->size())), s->begin()).first - first.begin());
        if (n < kLeast) return 0;
    }
    n = first.find_last_of("_-. ", n - 1) + 1;          /* 0 if there is none */
    if (n < kLeast) return 0;
    for (const auto* s : names) if (s->size() - n < kLeft) return 0;
    return n;
}

} // namespace ui
