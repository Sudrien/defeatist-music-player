/*
 * rtl_check.cpp -- rtl.cpp: letters joined, numbers, and what is left alone.
 * The joined forms are written by their codes, as Unicode's charts have them.
 *
 * SPDX-License-Identifier: MIT
 */
#include "rtl.h"

#include <cstdio>
#include <cstdlib>
#include <string>

static int failed;

static void check(const char* what, const std::string& in, const std::string& want) {
    const std::string got = ui::for_screen(in);
    if (got == want) return;
    std::printf("FAIL %s: %s is %s\n", what, in.c_str(), got.c_str());
    failed++;
}

static void dir(const std::string& t, bool want) {
    if (ui::right_to_left(t) == want) return;
    std::printf("FAIL direction of %s\n", t.c_str());
    failed++;
}

int main() {
    for (const char* t : {"", "A Name", "Café – naïve", "日本語", "Привет", "\xEF\x80\x8B", "a\xFF" "b"}) check("left alone", t, t);

    check("salam", "\u0633\u0644\u0627\u0645", "\uFEB3\uFEFC\uFEE1");
    check("farsi", "\u0641\u0627\u0631\u0633\u06CC", "\uFED3\uFE8E\uFEAD\uFEB3\uFBFD");
    check("pe, che, zhe, gaf", "\u067E\u0686\u0698 \u06AF\u06A9", "\uFB58\uFB7D\uFB8B \uFB94\uFB8F");
    check("a letter alone", "\u0628", "\uFE8F");
    check("lam and alef alone", "\u0644\u0627", "\uFEFB");
    check("qur'an, madda after re", "\u0642\u0631\u0622\u0646", "\uFED7\uFEAE\uFE81\uFEE5");
    check("a madda joined", "\u0628\u0622", "\uFE91\uFE82");
    check("half space parts mi and shavad", "\u0645\u06CC\u200C\u0634\u0648\u062F", "\uFEE3\uFBFD\uFEB7\uFEEE\uFEA9");
    check("vowel signs", "\u0645\u064F\u062D\u064E\u0645\u0651\u064E\u062F", "\uFEE3\uFEA4\uFEE4\uFEAA");
    check("a name from a Mac", "\u0627\u0653\u0628", "\uFE81\uFE8F");
    check("1405", "\u06F1\u06F4\u06F0\u06F5", "\u06F5\u06F0\u06F4\u06F1");
    check("a date", "\u06F1\u06F4/\u06F2.", "\u06F2/\u06F4\u06F1\u200E.");
    check("Arabic digits", "\u0661\u0662", "\u0662\u0661");
    check("0-9 as they are", "\u0628 12", "\uFE8F \u200E" "12");
    check("a time", "\u0628 12:30", "\uFE8F \u200E" "12:30");
    check("a time in a line from the left", "A \u0628 12:30", "A \uFE8F 30:12");
    check("brackets", "\u05D0 (Live).x", "\u05D0 (Live\u061C).x");
    check("hebrew", "\u05E9\u05DC\u05D5\u05DD", "\u05E9\u05DC\u05D5\u05DD");
    check("hebrew with points", "\u05E9\u05C1\u05B8\u05DC\u05D5\u05B9\u05DD", "\u05E9\u05DC\u05D5\u05DD");

    dir("", false);
    dir("12:30", false);
    dir("Radio \u0641", false);
    dir("12 \u0641 Radio", true);
    dir("\u06F1\u06F2 \u0641", true);
    dir("\u05E9 A", true);
    dir("日 \u05E9", false);

    /* Anything at all: no crash, under the sanitizers. */
    std::srand(1);
    for (int i = 0; i < 200000; i++) {
        std::string t;
        for (int n = std::rand() % 12; n > 0; n--) t += static_cast<char>(std::rand() % 4 ? 0xD6 + std::rand() % 6 : std::rand() % 256);
        ui::right_to_left(ui::for_screen(t));
    }
    std::printf(failed ? "rtl: %d failed\n" : "rtl: ok\n", failed);
    return failed ? 1 : 0;
}
