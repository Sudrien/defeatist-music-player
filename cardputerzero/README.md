# Defeatist for the CardputerZero

The player for M5Stack's CardputerZero, so far without its screen:
the Tab5's decoder and playlist, unchanged, and playback of its own.
`defeatist_play <folder>` plays from a terminal.

## Build and check on a PC

Needs CMake 3.25, Ninja, a C compiler, and libavcodec's headers
(`libavcodec-dev libavutil-dev` on Debian and Ubuntu).

    cmake -S . -B build/pc -G Ninja
    cmake --build build/pc
    ctest --test-dir build/pc --output-on-failure

Add `-DDEFEATIST_SANITIZE=ON` for ASan and UBSan.

## Build for the board

Needs `gcc-aarch64-linux-gnu` and `g++-aarch64-linux-gnu`. The first
configure downloads M5Stack's sysroot (435 MB) into `.cache/`;
`-DCM0_SDK_ROOT=<folder>` uses one you have.

    cmake -S . -B build/cp0 -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/cp0-aarch64-linux-gnu.cmake
    cmake --build build/cp0

Copy `build/cp0/decode_check` and `../m5tab5/test_audio_files` to the
board, then:

    ./decode_check test_audio_files             # every format, and seeking
    ./decode_check -f test_audio_files/*.ape    # how fast, as a multiple of real time

`DEFEATIST_LOG=3` before either prints the decoder's log.

## What is whose

- `../m5tab5/main`: the decoder and its seeking, shared with the Tab5.
- `src/codec`: `esp_audio_codec`'s calls, on libavcodec.
- `src/idf`, `src/platform`: what those files use of ESP-IDF, on Linux.
- `cmake/toolchains`: M5Stack's, MIT, with one addition marked in it.

libavcodec is the system's, linked and not included: Debian's build is
GPL, so it is never part of our package.
