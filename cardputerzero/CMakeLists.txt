# SPDX-License-Identifier: MIT
#
# The player for the M5Stack CardputerZero: the Tab5's decoder and
# playlist, from ../m5tab5/main unchanged, and an engine, an output and a
# screen of its own. README.md has the commands.

cmake_minimum_required(VERSION 3.25)
project(defeatist_cp0 LANGUAGES C CXX ASM)

# The tag it is built from; the workflow says (.github/workflows/
# cardputerzero.yml), and no file here is changed for a release.
set(DEFEATIST_RELEASE v0.0.0-dev CACHE STRING "Version, as a tag: vX.Y.Z or vX.Y.Z-suffix")
if(NOT DEFEATIST_RELEASE MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+(-[A-Za-z0-9.]+)?)$")
    message(FATAL_ERROR "DEFEATIST_RELEASE is ${DEFEATIST_RELEASE}, not vX.Y.Z or vX.Y.Z-suffix")
endif()
set(DEFEATIST_VERSION "${CMAKE_MATCH_1}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
option(DEFEATIST_SANITIZE "Build with ASan and UBSan" OFF)
option(DEFEATIST_TSAN "Build with ThreadSanitizer" OFF)
if(DEFEATIST_TSAN)
    add_compile_options(-fsanitize=thread -g)
    add_link_options(-fsanitize=thread)
endif()
if(DEFEATIST_SANITIZE)
    # Locals on the stack, where netdec.c measures what is left of it.
    add_compile_options(-fsanitize=address,undefined --param=asan-use-after-return=0 -fno-omit-frame-pointer -g)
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

# minimp3 and WavPack, at the Tab5's pins, into the Tab5's (ignored) folders.
include("${TAB5}/cmake/vendored.cmake")

# libavcodec and its siblings: the system's, linked as shared libraries and
# NEVER put in our package -- Debian's build of them is GPL, and the .deb
# names them in Depends instead (ARCHITECTURE.md, 9012).
add_library(avcodec_system INTERFACE)
if(CMAKE_CROSSCOMPILING)
    # The board's image has the libraries and not their headers, which are
    # fetched at a release with the same major versions. avconfig.h is what
    # FFmpeg's configure would write: two facts about the CPU.
    set(_lib "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu")
    foreach(_so libavformat.so.61 libavcodec.so.61 libswscale.so.8 libavutil.so.59)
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
    pkg_check_modules(AV REQUIRED IMPORTED_TARGET "libavcodec>=59.24" libavutil libavformat libswscale)
    target_link_libraries(avcodec_system INTERFACE PkgConfig::AV)
endif()
find_package(Threads REQUIRED)

# libcurl: the system's too, for radio, and by the same rule.
if(CMAKE_CROSSCOMPILING)
    add_library(curl_system INTERFACE)
    target_link_libraries(curl_system INTERFACE "${_lib}/libcurl.so.4")
else()
    pkg_check_modules(CURL REQUIRED IMPORTED_TARGET "libcurl>=7.85")
    add_library(curl_system ALIAS PkgConfig::CURL)
endif()

# libsystemd's D-Bus, for Bluetooth: the system's as well. Its headers are in
# the board's image.
if(CMAKE_CROSSCOMPILING)
    add_library(systemd_system INTERFACE)
    target_link_libraries(systemd_system INTERFACE "${_lib}/libsystemd.so.0")
else()
    pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET "libsystemd>=247")
    add_library(systemd_system ALIAS PkgConfig::SYSTEMD)
endif()

# OpenSSL, for the browser's page: the system's, with its headers, too.
if(CMAKE_CROSSCOMPILING)
    add_library(openssl_system INTERFACE)
    target_link_libraries(openssl_system INTERFACE "${_lib}/libssl.so.3" "${_lib}/libcrypto.so.3")
else()
    pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET "openssl>=3.0")
    add_library(openssl_system ALIAS PkgConfig::OPENSSL)
endif()

# The decoder: the Tab5's files, and what they stand on here.
set(TAB5_DECODER_SOURCES
    "${TAB5}/main/decoder.c"
    "${TAB5}/main/cbrseek.c"
    "${TAB5}/main/flacseek.c"
    "${TAB5}/main/oggseek.c"
    "${TAB5}/main/tsseek.c"
    "${TAB5}/main/mp4seek.c"
    "${TAB5}/main/id3chap.c"
    "${TAB5}/main/midifile.c"
    "${TAB5}/main/fmsynth.c"
    "${TAB5}/main/midiplay.c"
    "${TAB5}/main/duration.c"
    "${TAB5}/main/cuedir.c"
    "${TAB5}/main/tagextra.c"
)
# As the Tab5's components/wavpack/CMakeLists.txt has them.
set(WAVPACK_SOURCES common_utils.c decorr_utils.c entropy_utils.c open_utils.c read_words.c
    unpack.c unpack_floats.c unpack_seek.c unpack_utils.c)
list(TRANSFORM WAVPACK_SOURCES PREPEND "${TAB5}/components/wavpack/")
set_source_files_properties(${WAVPACK_SOURCES} PROPERTIES COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS NO_TAGS)
add_library(defeatist_decoder STATIC
    ${WAVPACK_SOURCES}
    ${TAB5_DECODER_SOURCES}
    src/codec/simple_dec_av.c
    src/platform/idf_compat.c
    src/platform/storage_linux.c
    src/mpd/vfs.c
)
target_include_directories(defeatist_decoder PUBLIC
    src/idf
    src/codec
    src/mpd
    "${TAB5}/main"
    "${TAB5}/components/minimp3"
    "${TAB5}/components/wavpack"
    "${feckless_SOURCE_DIR}/components/feckless_storage_handler/include"
)
target_compile_definitions(defeatist_decoder PUBLIC _GNU_SOURCE _FILE_OFFSET_BITS=64)
target_compile_options(defeatist_decoder PRIVATE -Wall -Wextra)
# The Tab5's own build does not ask for -Wextra of these.
set_source_files_properties(${TAB5_DECODER_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-extra;-Wno-unused-function")
set_source_files_properties("${TAB5}/main/cuedir.c" PROPERTIES
    COMPILE_OPTIONS "-Wno-extra;-Wno-unused-function;-DVFS_PATHS;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/mpd/vfs.h")
# More than the Tab5's: a full arrangement has none cut.
set_property(SOURCE "${TAB5}/main/decoder.c" APPEND PROPERTY COMPILE_DEFINITIONS FMSYNTH_VOICES=64)
target_link_libraries(defeatist_decoder PUBLIC avcodec_system Threads::Threads m)

# Playback: the Tab5's playlist, the engine over it, and the sound card.
# miniaudio is one header, and reaches ALSA or PulseAudio with dlopen, so
# nothing links against either.
fetch_source(miniaudio https://github.com/mackron/miniaudio.git 0.11.25 GIT_SHALLOW TRUE)
# cJSON is for the loudness sidecar; the Tab5 has the same version.
fetch_source(cjson https://github.com/DaveGamble/cJSON.git v1.7.19 GIT_SHALLOW TRUE)
set(TAB5_PLAYLIST_SOURCES "${TAB5}/main/playlist.c" "${TAB5}/main/mpdqueue.c"
    "${TAB5}/main/loudness.c" "${TAB5}/main/replaygain.c"
    "${TAB5}/main/id3tag.c" "${TAB5}/main/covertag.c" "${TAB5}/main/folderart.c")
set_source_files_properties(${TAB5_PLAYLIST_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-extra")
set_source_files_properties("${TAB5}/main/replaygain.c" PROPERTIES
    COMPILE_OPTIONS "-Wno-extra;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/fat_date.h;-DREPLAYGAIN_STAT=fat_date_stat;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/on_disk.h;-DREPLAYGAIN_ON_DISK=file_on_disk")
add_library(defeatist_player STATIC
    ${TAB5_PLAYLIST_SOURCES}
    src/engine/effects.cpp
    src/engine/player_engine.cpp
    "${TAB5}/main/fx.c"
    "${TAB5}/main/varispeed.c"
    "${TAB5}/main/netdec.c"
    src/net/http.cpp
    src/net/netstream_curl.cpp
    "${cjson_SOURCE_DIR}/cJSON.c"
    src/platform/on_disk.c
    src/app/measure.cpp
    src/app/music_server.cpp
    src/app/podcasts.cpp
    src/app/settings.cpp
    src/app/track_info.cpp
    src/net/downloads.cpp
    src/net/lan.cpp
    src/net/music_source.cpp
    src/net/pod_source.cpp
    src/net/podparse.c
    "${TAB5}/main/flacenc.c"
    src/app/flac_file.cpp
    src/platform/alsa_ctl.cpp
    src/platform/audio_play.cpp
    src/platform/realtime.cpp
    src/platform/audio_record.cpp
    src/platform/bluealsa.cpp
    src/platform/bluetooth.cpp
    src/platform/fat_date.c
    src/platform/hotspot.cpp
)
target_include_directories(defeatist_player PRIVATE "${feckless_SOURCE_DIR}/components/feckless_image_handler/include")
target_include_directories(defeatist_player PUBLIC src/app src/engine src/net src/platform)
target_compile_definitions(defeatist_player PUBLIC "DEFEATIST_VERSION=\"${DEFEATIST_VERSION}\"")
target_include_directories(defeatist_player SYSTEM PRIVATE "${miniaudio_SOURCE_DIR}" "${cjson_SOURCE_DIR}")
target_compile_options(defeatist_player PRIVATE -Wall -Wextra)
target_link_libraries(defeatist_player PUBLIC defeatist_decoder curl_system systemd_system ${CMAKE_DL_LIBS})

# The page for a browser: the Tab5's, its protocol and its rules for who may,
# over a server of our own.
set(TAB5_REMOTE_SOURCES "${TAB5}/main/remoteproto.c" "${TAB5}/main/portalweb.c" "${TAB5}/main/i18n.c")
set_source_files_properties("${TAB5}/main/remoteproto.c" PROPERTIES
    COMPILE_DEFINITIONS "REMOTEPROTO_VOLUMES=\"/music\",\"/podcasts\",\"/home\",\"/drive\"")
set_source_files_properties(src/web/web_page.S PROPERTIES
    COMPILE_OPTIONS "-DWEB_PAGE=\"${CMAKE_CURRENT_SOURCE_DIR}/src/web/page.html.gz\";-DWEB_ICON=\"${TAB5}/main/favicon.ico\""
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/web/page.html.gz;${TAB5}/main/favicon.ico")
add_library(defeatist_web STATIC
    ${TAB5_REMOTE_SOURCES}
    src/app/folder.cpp
    src/app/stations.cpp
    src/i18n/i18n_tab.c
    src/web/certificate.cpp
    src/web/http_server.cpp
    src/web/remote.cpp
    src/web/web_page.S
    src/web/web_pods.cpp
)
target_include_directories(defeatist_web PUBLIC src/web)
target_compile_options(defeatist_web PRIVATE -Wall -Wextra)
target_link_libraries(defeatist_web PUBLIC defeatist_player openssl_system
    $<IF:$<BOOL:${CMAKE_CROSSCOMPILING}>,${_lib}/libz.so,z>)     # i18n.c's

# The Tab5's MPD server and the library it reads, as they are: src/mpd has
# what they stand on here. src/mpd/idf is for them alone.
set(TAB5_MPD_SOURCES "${TAB5}/main/mpd.c" "${TAB5}/main/mpdproto.c" "${TAB5}/main/mpdidle.c" "${TAB5}/main/mpdmode.c"
    "${TAB5}/main/mpdfilter.c" "${TAB5}/main/mpduri.c" "${TAB5}/main/uireq.c" "${TAB5}/main/urlclean.c" "${TAB5}/main/m3uline.c"
    "${TAB5}/main/casefold_tab.c" "${TAB5}/main/medialib.c" "${TAB5}/main/mediacat.c" "${TAB5}/main/mediasync.c" "${TAB5}/main/mediawalk.c")
set_source_files_properties(${TAB5_MPD_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-extra")
add_library(defeatist_mpd STATIC
    ${TAB5_MPD_SOURCES}
    src/mpd/mediadir_linux.c
    src/mpd/mpd_side.c
    src/mpd/player.cpp
    src/mpd/tasks.c
)
target_include_directories(defeatist_mpd PRIVATE src/mpd/idf)
target_compile_definitions(defeatist_mpd PRIVATE "MPD_PORT=mpdside_port()" "MPD_OUTPUT_NAME=\"CardputerZero\"" NETBUDGET_MPD_CLIENTS=8)
target_compile_options(defeatist_mpd PRIVATE -Wall -Wextra
    "$<$<COMPILE_LANGUAGE:C>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/src/mpd/tasks.h>")
target_include_directories(defeatist_mpd SYSTEM PRIVATE "${cjson_SOURCE_DIR}")
target_link_libraries(defeatist_mpd PUBLIC defeatist_web)

add_executable(defeatist_play tools/defeatist_play.cpp)
target_compile_options(defeatist_play PRIVATE -Wall -Wextra)
target_link_libraries(defeatist_play PRIVATE defeatist_player)

# The app: LVGL, compiled from its sources with src/config's settings --
# SDL's window on a PC, the framebuffer on the board.
option(DEFEATIST_APP "Build the app with its screen" ON)
if(DEFEATIST_APP)
    fetch_source(lvgl https://github.com/lvgl/lvgl.git v9.5.0 GIT_SHALLOW TRUE)
    file(GLOB_RECURSE LVGL_SOURCES "${lvgl_SOURCE_DIR}/src/*.c")
    add_library(lvgl STATIC ${LVGL_SOURCES})
    target_include_directories(lvgl SYSTEM PUBLIC "${lvgl_SOURCE_DIR}")
    target_include_directories(lvgl PUBLIC src/config)
    target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
    target_compile_options(lvgl PRIVATE -w)
    if(CMAKE_CROSSCOMPILING)
        target_compile_definitions(lvgl PUBLIC USE_DESKTOP=0 APP_USE_DRM=0)
        target_include_directories(lvgl SYSTEM PUBLIC
            "${CMAKE_SYSROOT}/usr/include/freetype2" "${CMAKE_SYSROOT}/usr/include/libpng16")
        foreach(_name freetype png16 z)
            find_library(LIB_${_name} NAMES ${_name} PATHS "${_lib}" NO_DEFAULT_PATH REQUIRED NO_CMAKE_FIND_ROOT_PATH)
            target_link_libraries(lvgl PUBLIC "${LIB_${_name}}")
        endforeach()
    else()
        target_compile_definitions(lvgl PUBLIC USE_DESKTOP=1)
        pkg_check_modules(DESKTOP REQUIRED IMPORTED_TARGET sdl2 freetype2 libpng zlib)
        target_link_libraries(lvgl PUBLIC PkgConfig::DESKTOP)
    endif()
    target_link_libraries(lvgl PUBLIC Threads::Threads m)

    add_executable(defeatist
        src/app/main.cpp
        src/app/favorites.cpp
        src/net/directory.cpp
        src/ui/arrow.cpp
        src/ui/bluetooth_page.cpp
        src/ui/browser_page.cpp
        src/ui/fonts.cpp
        src/ui/fx_page.cpp
        src/ui/hotspot_page.cpp
        src/ui/level_bar.cpp
        src/ui/list_view.cpp
        src/ui/mpd_page.cpp
        src/ui/music_page.cpp
        src/ui/playback_page.cpp
        src/ui/podcast_page.cpp
        src/ui/radio_page.cpp
        src/ui/record_page.cpp
        src/ui/rtl.cpp
        src/ui/settings_page.cpp
        src/ui/shell.cpp
        src/ui/turned.cpp
        src/ui/store_assets/store_status_assets.c
        src/ui/store_assets/cp0_status_ethernet.c
        src/platform/backlight.cpp
        src/platform/device_status.cpp
        src/platform/linux_input.cpp
        src/platform/screenshot_service.cpp
    )
    # The template's, whose PC build makes its status up.
    set_source_files_properties(src/platform/device_status.cpp PROPERTIES COMPILE_OPTIONS -Wno-unused-function)
    target_include_directories(defeatist PRIVATE src/app src/ui src/ui/store_assets)
    target_compile_options(defeatist PRIVATE -Wall -Wextra)
    target_link_libraries(defeatist PRIVATE defeatist_mpd lvgl)
    if(CMAKE_CROSSCOMPILING)
        include(cmake/package.cmake)
    endif()
endif()

enable_testing()
if(DEFEATIST_APP AND NOT CMAKE_CROSSCOMPILING)
    # The board's side of linux_input.cpp, on pipes for devices.
    add_executable(input_check tools/input_check.cpp src/platform/linux_input.cpp)
    target_include_directories(input_check PRIVATE src/platform)
    target_compile_options(input_check PRIVATE -Wall -Wextra -UUSE_DESKTOP -DUSE_DESKTOP=0
                           -U_FORTIFY_SOURCE)      # with it, read is another function
    target_compile_definitions(input_check PRIVATE "APP_KEY_INPUT_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/input_check.tmp\"")
    target_link_options(input_check PRIVATE -Wl,--wrap=ioctl -Wl,--wrap=read)
    target_link_libraries(input_check PRIVATE lvgl)
    add_test(NAME input COMMAND input_check)
endif()
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME i18n COMMAND Python3::Interpreter "${TAB5}/tools/i18n.py"
             --src src --yml i18n --out src/i18n/i18n_tab.c check
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME page COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/web_page.py" check)
endif()
add_executable(rtl_check tools/rtl_check.cpp src/ui/rtl.cpp)
target_include_directories(rtl_check PRIVATE src/ui)
target_compile_options(rtl_check PRIVATE -Wall -Wextra)
add_test(NAME rtl COMMAND rtl_check)
add_executable(turned_check tools/turned_check.cpp src/ui/turned.cpp)
target_include_directories(turned_check PRIVATE src/ui)
target_compile_options(turned_check PRIVATE -Wall -Wextra)
add_test(NAME turned COMMAND turned_check)
add_executable(backlight_check tools/backlight_check.cpp src/platform/backlight.cpp)
target_include_directories(backlight_check PRIVATE src/platform)
target_compile_definitions(backlight_check PRIVATE USE_DESKTOP=1)
add_test(NAME backlight COMMAND backlight_check "${CMAKE_CURRENT_BINARY_DIR}/backlight_check.tmp")
add_executable(engine_check tools/engine_check.cpp)
target_compile_options(engine_check PRIVATE -Wall -Wextra)
target_link_libraries(engine_check PRIVATE defeatist_player)
add_test(NAME engine COMMAND engine_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/engine_check.tmp")

add_executable(radio_check tools/radio_check.cpp)
target_compile_options(radio_check PRIVATE -Wall -Wextra)
target_link_libraries(radio_check PRIVATE defeatist_player)
add_test(NAME radio COMMAND radio_check "${TAB5}/test_audio_files")

add_executable(podcast_check tools/podcast_check.cpp)
target_compile_options(podcast_check PRIVATE -Wall -Wextra)
target_link_libraries(podcast_check PRIVATE defeatist_player)
add_test(NAME podcast COMMAND podcast_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/podcast_check.tmp")

add_executable(music_check tools/music_check.cpp)
target_compile_options(music_check PRIVATE -Wall -Wextra)
target_link_libraries(music_check PRIVATE defeatist_player)
add_test(NAME music COMMAND music_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/music_check.tmp")

add_executable(record_check tools/record_check.cpp)
target_compile_options(record_check PRIVATE -Wall -Wextra)
target_link_libraries(record_check PRIVATE defeatist_player)
add_test(NAME record COMMAND record_check "${CMAKE_CURRENT_BINARY_DIR}/record_check.tmp")

add_executable(web_check tools/web_check.cpp)
target_compile_options(web_check PRIVATE -Wall -Wextra)
target_link_libraries(web_check PRIVATE defeatist_web)
add_test(NAME web COMMAND web_check "${CMAKE_CURRENT_BINARY_DIR}/web_check.tmp")

add_executable(mpd_check tools/mpd_check.cpp)
target_compile_options(mpd_check PRIVATE -Wall -Wextra)
target_link_libraries(mpd_check PRIVATE defeatist_mpd)
add_test(NAME mpd COMMAND mpd_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/mpd_check.tmp")

add_executable(info_check tools/info_check.cpp)
target_compile_options(info_check PRIVATE -Wall -Wextra)
target_link_libraries(info_check PRIVATE defeatist_player)
add_test(NAME info COMMAND info_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/info_check.tmp")

add_executable(measure_check tools/measure_check.cpp)
target_compile_options(measure_check PRIVATE -Wall -Wextra)
target_link_libraries(measure_check PRIVATE defeatist_player)
add_test(NAME measure COMMAND measure_check "${TAB5}/test_audio_files" "${CMAKE_CURRENT_BINARY_DIR}/measure_check.tmp")

add_executable(bluetooth_check tools/bluetooth_check.cpp)
target_compile_options(bluetooth_check PRIVATE -Wall -Wextra)
target_link_libraries(bluetooth_check PRIVATE defeatist_player)
find_program(DBUS_DAEMON dbus-daemon)
if(DBUS_DAEMON)
    add_test(NAME bluetooth COMMAND bluetooth_check "${DBUS_DAEMON}")
endif()

add_executable(realtime_check tools/realtime_check.cpp)
target_compile_options(realtime_check PRIVATE -Wall -Wextra)
target_link_libraries(realtime_check PRIVATE defeatist_player)
if(DBUS_DAEMON)
    add_test(NAME realtime COMMAND realtime_check "${DBUS_DAEMON}")
endif()

add_executable(hotspot_check tools/hotspot_check.cpp)
target_compile_options(hotspot_check PRIVATE -Wall -Wextra)
target_link_libraries(hotspot_check PRIVATE defeatist_player)
if(DBUS_DAEMON)
    add_test(NAME hotspot COMMAND hotspot_check "${DBUS_DAEMON}")
endif()

add_executable(decode_check tools/decode_check.c)
target_compile_options(decode_check PRIVATE -Wall -Wextra)
target_link_libraries(decode_check PRIVATE defeatist_decoder)
add_test(NAME decode COMMAND decode_check "${TAB5}/test_audio_files")
