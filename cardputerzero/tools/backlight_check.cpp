// backlight_check -- the brightness keys' steps (src/platform/backlight.cpp)
// on plain files standing in for the backlight's. `ctest`.
//
// SPDX-License-Identifier: MIT
#include "backlight.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { ++fails; printf("FAIL %s\n", m); } else printf("ok %s\n", m); } while (0)

static std::string dir;
static void put(const char* name, int v) { std::ofstream(dir + "/" + name) << v << "\n"; }
static int raw() { int v = -9; std::ifstream(dir + "/brightness") >> v; return v; }

int main(int argc, char** argv) {
    dir = std::string(argc > 1 ? argv[1] : "/tmp") + "/backlight_check";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string err;
    using platform::step_brightness;

    put("max_brightness", 255);
    put("brightness", 255);
    CHECK(step_brightness(dir, -1, err) == 90 && raw() == 229, "down from full: 90 %");
    bool tens = true;
    for (int p = 80; p >= 10; p -= 10) tens = tens && step_brightness(dir, -1, err) == p;
    CHECK(tens && raw() == 25, "down by tens to 10 %");
    CHECK(step_brightness(dir, -1, err) == 10 && raw() == 25, "never below 10 %, never dark");
    tens = true;
    for (int p = 20; p <= 100; p += 10) tens = tens && step_brightness(dir, 1, err) == p;
    CHECK(tens && raw() == 255, "up by tens to full");
    CHECK(step_brightness(dir, 1, err) == 100 && raw() == 255, "never above full");

    put("brightness", 0);
    CHECK(step_brightness(dir, 1, err) == 10 && raw() == 25, "up from dark: 10 %");
    put("brightness", 0);
    CHECK(step_brightness(dir, -1, err) == 10 && raw() == 25, "down from dark: 10 %");

    // Coarser than the steps: every press that can move it does.
    put("max_brightness", 7);
    put("brightness", 1);
    bool moves = true;
    for (int was = raw(); was < 7; was = raw()) {
        if (step_brightness(dir, 1, err) < 0 || raw() <= was) { moves = false; break; }
    }
    CHECK(moves && raw() == 7, "7 levels: every press up moves");
    for (int was = raw(); was > 1; was = raw()) {
        if (step_brightness(dir, -1, err) < 0 || raw() >= was) { moves = false; break; }
    }
    CHECK(moves && raw() == 1, "7 levels: every press down moves");

    err.clear();
    CHECK(step_brightness("", 1, err) == -1 && !err.empty(), "no backlight: says so");
    err.clear();
    CHECK(step_brightness(dir + "/none", 1, err) == -1 && !err.empty(), "no such device: says so");
    put("max_brightness", 0);
    err.clear();
    CHECK(step_brightness(dir, 1, err) == -1 && !err.empty(), "max_brightness 0: refused");
    return fails ? 1 : 0;
}
