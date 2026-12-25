# Fetch the header-only libraries this project vendors, at configure time.
#
# Both are pinned to a commit, not a branch, and every file is checked
# against a SHA256. Nothing here is committed to the repository, so the
# pin is the only thing that decides what a fresh clone gets -- a branch
# name would mean two clones a month apart build different code, and the
# minimp3 symbol collision this project already had to work around would
# come back for whoever cloned second.
#
# tools/fetch_vendored.sh does the same thing from a shell, for anyone
# who would rather see the files land before building. This runs
# automatically; that one is manual. Neither is required if the files are
# already present.
#
# Downloading during a build is a real cost: it needs the network the
# first time, and it fails on an air-gapped machine. That is why the
# error message below names the script rather than just reporting a
# failed download -- the files can be carried in by any means and the
# build will not care.
#
# SPDX-License-Identifier: MIT

set(MINIMP3_COMMIT ea99364f61c14656440e8d77e9c233ccf3124633)
# 10011: 5.9.0. Sources, not headers: components/wavpack/CMakeLists.txt.
set(WAVPACK_COMMIT 5803634a030e2a11dba602ba057b89cc34486c67)
# 8069: pngle, stb_image and J40 are fetched by feckless_image_handler's own
# cmake/vendored.cmake now, at the same commits (its README has the pins).

# The font is no longer fetched here. ark12 (feckless-graphics-handler's
# fonts/ark12 since 6055) is generated from
# Ark Pixel Font by tools/gen_ark12.py and committed, because Ark ships
# one PNG per glyph rather than a header -- there is no single file to
# pin, and pulling a 17 MB archive on every fresh configure to extract
# 350 of them is a worse trade than 4 KB in git. The generated header
# records the upstream commit it came from, which is the same guarantee
# the SHA256 checks below provide, moved to a place that can hold it.

# vendored_fetch(<url> <destination> <sha256>)
function(vendored_fetch url dest sha)
    get_filename_component(name "${dest}" NAME)

    if(EXISTS "${dest}")
        file(SHA256 "${dest}" have)
        if(have STREQUAL "${sha}")
            return()
        endif()
        # A stale file from an older pin, or a half-written download.
        # Replacing it is safe: it is gitignored, so nothing local is
        # lost, and leaving it would fail the build with a confusing
        # mismatch on every subsequent configure.
        message(STATUS "vendored: ${name} does not match the pin, refetching")
        file(REMOVE "${dest}")
    endif()

    message(STATUS "vendored: fetching ${name}")

    # Downloaded to a temporary name and checked by hand rather than with
    # EXPECTED_HASH. EXPECTED_HASH raises its own FATAL_ERROR the instant
    # the hash differs, which skips everything below -- so the message
    # never appears and, worse, the rejected file is left in place for
    # the next configure to trip over. Verifying afterwards keeps both
    # the cleanup and the explanation.
    # 10013: tried again, as tools/fetch_vendored.sh does: GitHub answers with
    # a 503 now and then. A file that came and does not match is not.
    foreach(wait 1 2 4 8 16 0)
        file(DOWNLOAD "${url}" "${dest}.tmp" TLS_VERIFY ON STATUS status)
        list(GET status 0 code)
        if(code EQUAL 0 OR wait EQUAL 0)
            break()
        endif()
        list(GET status 1 reason)
        message(STATUS "vendored: ${name}: ${reason}; again in ${wait} s")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${wait})
    endforeach()

    if(code EQUAL 0)
        file(SHA256 "${dest}.tmp" got)
        if(NOT got STREQUAL "${sha}")
            set(code 1)
            set(reason "SHA256 mismatch: expected ${sha}, got ${got}")
        endif()
    else()
        list(GET status 1 reason)
    endif()

    if(NOT code EQUAL 0)
        file(REMOVE "${dest}.tmp")
        message(FATAL_ERROR
            "Could not fetch ${name}: ${reason}\n"
            "\n"
            "This file is not committed to the repository. If this "
            "machine has no network access, fetch it elsewhere with "
            "./tools/fetch_vendored.sh and copy components/ across; the "
            "build only cares that the files exist and match the pin.\n"
            "\n"
            "A mismatch rather than a network failure means upstream "
            "moved or the pin is wrong. Do not just update the hash: "
            "minimp3 adding an exported symbol is exactly the case "
            "components/minimp3/minimp3_prefix.h has to be updated for.")
    endif()

    file(RENAME "${dest}.tmp" "${dest}")
endfunction()

set(_minimp3_base
    "https://raw.githubusercontent.com/lieff/minimp3/${MINIMP3_COMMIT}")
set(_minimp3_dir "${CMAKE_CURRENT_LIST_DIR}/../components/minimp3")

vendored_fetch("${_minimp3_base}/minimp3.h"
               "${_minimp3_dir}/minimp3.h"
               57e437c5c1f0e8b243885d3929c8973b5e6c778451e0100ab4251d19915cb3ad)
vendored_fetch("${_minimp3_base}/minimp3_ex.h"
               "${_minimp3_dir}/minimp3_ex.h"
               8437f3fc1d4d8ab2269a1624f5380a08df1967a048f8887789bae6e25db7db79)

set(_wavpack_base
    "https://raw.githubusercontent.com/dbry/WavPack/${WAVPACK_COMMIT}")
set(_wavpack_dir "${CMAKE_CURRENT_LIST_DIR}/../components/wavpack")

vendored_fetch("${_wavpack_base}/COPYING"
               "${_wavpack_dir}/COPYING"
               1703dd391c9b422910287add8483a27d9bead0b0b5ccd6d5017e995a7192b3e2)
vendored_fetch("${_wavpack_base}/include/wavpack.h"
               "${_wavpack_dir}/wavpack.h"
               3c61d65511e258c5dc120a6daaee626d6a1051f3254ca9b67ac654a8f6212a97)
vendored_fetch("${_wavpack_base}/src/wavpack_local.h"
               "${_wavpack_dir}/wavpack_local.h"
               51e187bb5ddb91723808a37c570e661b258e99947dd986481163a27d8f12fd01)
vendored_fetch("${_wavpack_base}/src/common_utils.c"
               "${_wavpack_dir}/common_utils.c"
               cebbeaddba2982100d4cbc8bba53fa623189dac90f7342196bff9e74c5631a38)
vendored_fetch("${_wavpack_base}/src/decorr_utils.c"
               "${_wavpack_dir}/decorr_utils.c"
               3dc93ee065ed9459dfc534614112dcf420c0aa59d222b743157128f4df166110)
vendored_fetch("${_wavpack_base}/src/entropy_utils.c"
               "${_wavpack_dir}/entropy_utils.c"
               3d750a714829230d09a09701943c40ac10d8d3a8e4145fe9ca353205a18320d1)
vendored_fetch("${_wavpack_base}/src/open_utils.c"
               "${_wavpack_dir}/open_utils.c"
               d1d198ba6d0b6efd11745856dd8a988bf770bccf659ca6aaea557a110c6acaee)
vendored_fetch("${_wavpack_base}/src/read_words.c"
               "${_wavpack_dir}/read_words.c"
               f35764aebeb8f0a304b453b4a86b4193093551f629f9c5cc8dcb4f444ff6cc1b)
vendored_fetch("${_wavpack_base}/src/unpack.c"
               "${_wavpack_dir}/unpack.c"
               bba495a5c33f432d8acd82a36a52d79d0d2ff7d05a1a5bc6e110ab7a92a9391c)
vendored_fetch("${_wavpack_base}/src/unpack_utils.c"
               "${_wavpack_dir}/unpack_utils.c"
               5e5487d7d97f33334f5b3e5ce719ce06dcec01ee9a08e08e3b7adacd2730190f)
vendored_fetch("${_wavpack_base}/src/unpack_seek.c"
               "${_wavpack_dir}/unpack_seek.c"
               e4d3c68cf3ff325ca20faa67cf23730f3b72edeb36cdbdfebf9255d0d06a867a)
vendored_fetch("${_wavpack_base}/src/unpack_floats.c"
               "${_wavpack_dir}/unpack_floats.c"
               d4b7c9664d43bc284909835cf38e0a70c3a518f7eb10dc4f92e78d559505b3d1)
vendored_fetch("${_wavpack_base}/src/wavpack_version.h"
               "${_wavpack_dir}/wavpack_version.h"
               bfc6435383f32d4ce39d28dd82f17e823e4df63d392b0e7c2b069b3ddfbd5874)
