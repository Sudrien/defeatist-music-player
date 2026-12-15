# SPDX-License-Identifier: MIT
#
# The player for the M5Stack CardputerZero, so far its decoder: the Tab5's
# own, from ../m5tab5/main unchanged, on Linux. README.md has the commands.

cmake_minimum_required(VERSION 3.25)
project(defeatist_cp0 VERSION 0.0.1 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
option(DEFEATIST_SANITIZE "Build with ASan and UBSan" OFF)
if(DEFEATIST_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
endif()

# Before the include, which sets its own default.
set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.cache/deps" CACHE PATH "Where fetched sources are kept")
include(FetchContent)
get_filename_component(TAB5 "${CMAKE_CURRENT_SOURCE_DIR}/../m5tab5" ABSOLUTE)

# Sources to compile or include against, with no CMake project of theirs
# run: SOURCE_SUBDIR names a directory that has no CMakeLists.txt.
function(fetch_source name url commit)
    FetchContent_Declare(${name} GIT_REPOSITORY "${url}" GIT_TAG "${commit}"
                         SOURCE_SUBDIR no-cmake-project ${ARGN})
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# feckless-libs' headers, at the commit the Tab5 builds with: the one pin
# is m5tab5/dependencies.lock's, read rather than repeated.
file(READ "${TAB5}/dependencies.lock" _lock)
if(NOT _lock MATCHES "path: components/feckless_storage_handler[^/]*version: ([0-9a-f]+)")
    message(FATAL_ERROR "no feckless_storage_handler commit in ${TAB5}/dependencies.lock")
endif()
fetch_source(feckless https://github.com/Sudrien/feckless-libs-for-m5tab5.git "${CMAKE_MATCH_1}")

# minimp3, at the Tab5's pin, into the Tab5's (ignored) folder.
include("${TAB5}/cmake/vendored.cmake")

# libavcodec and libavutil: the system's, linked as shared libraries and
# NEVER put in our package -- Debian's build of them is GPL, and the .deb
# names them in Depends instead (ARCHITECTURE.md, 9012).
add_library(avcodec_system INTERFACE)
if(CMAKE_CROSSCOMPILING)
    # The board's image has the libraries and not their headers, which are
    # fetched at a release with the same major versions. avconfig.h is what
    # FFmpeg's configure would write: two facts about the CPU.
    set(_lib "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu")
    foreach(_so libavcodec.so.61 libavutil.so.59)
        if(NOT EXISTS "${_lib}/${_so}")
            message(FATAL_ERROR "${_lib}/${_so} is missing: if the board's image has moved "
                                "to another FFmpeg, move the headers below with it")
        endif()
        target_link_libraries(avcodec_system INTERFACE "${_lib}/${_so}")
    endforeach()
    # A tag, for a shallow clone: its history is half a gigabyte.
    fetch_source(ffmpeg https://github.com/FFmpeg/FFmpeg.git n7.1.1 GIT_SHALLOW TRUE)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg/libavutil/avconfig.h"
         "#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n")
    target_include_directories(avcodec_system SYSTEM INTERFACE
        "${ffmpeg_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(AV REQUIRED IMPORTED_TARGET "libavcodec>=59.24" libavutil)
    target_link_libraries(avcodec_system INTERFACE PkgConfig::AV)
endif()
find_package(Threads REQUIRED)

# The decoder: the Tab5's files, and what they stand on here.
set(TAB5_DECODER_SOURCES
    "${TAB5}/main/decoder.c"
    "${TAB5}/main/cbrseek.c"
    "${TAB5}/main/flacseek.c"
    "${TAB5}/main/oggseek.c"
    "${TAB5}/main/tsseek.c"
    "${TAB5}/main/mp4seek.c"
    "${TAB5}/main/duration.c"
    "${TAB5}/main/cuedir.c"
    "${TAB5}/main/tagextra.c"
)
add_library(defeatist_decoder STATIC
    ${TAB5_DECODER_SOURCES}
    src/codec/simple_dec_av.c
    src/platform/idf_compat.c
    src/platform/storage_linux.c
)
target_include_directories(defeatist_decoder PUBLIC
    src/idf
    src/codec
    "${TAB5}/main"
    "${TAB5}/components/minimp3"
    "${feckless_SOURCE_DIR}/components/feckless_storage_handler/include"
)
target_compile_definitions(defeatist_decoder PUBLIC _GNU_SOURCE _FILE_OFFSET_BITS=64)
target_compile_options(defeatist_decoder PRIVATE -Wall -Wextra)
# The Tab5's own build does not ask for -Wextra of these.
set_source_files_properties(${TAB5_DECODER_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-extra;-Wno-unused-function")
target_link_libraries(defeatist_decoder PUBLIC avcodec_system Threads::Threads m)

enable_testing()
add_executable(decode_check tools/decode_check.c)
target_compile_options(decode_check PRIVATE -Wall -Wextra)
target_link_libraries(decode_check PRIVATE defeatist_decoder)
add_test(NAME decode COMMAND decode_check "${TAB5}/test_audio_files")
