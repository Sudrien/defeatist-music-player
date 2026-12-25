#!/usr/bin/env sh
#
# Fetch the libraries this project vendors at a pinned commit:
#
#   minimp3   -- MP3 decode (Layers I/II/III, free format, gapless). CC0-1.0
#   WavPack   -- the part of it that decodes. BSD-3-Clause
#
# (pngle, stb_image and J40 are feckless_image_handler's since 8069, and
# fetched by its own cmake/vendored.cmake.)
#
# The fonts are not here: they are generated and committed in
# feckless-libs-for-m5tab5/components/feckless_graphics_handler (fonts/, tools/gen_ark12.py).
#
# You do not normally need to run this: cmake/vendored.cmake fetches the
# same files, from the same pinned commits, at configure time. This is
# here for fetching them ahead of a build, or on a machine with network
# access so they can be carried to one without.
#
# The files are gitignored, not committed.
#
# --revert removes them.
#
# SPDX-License-Identifier: MIT

set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
MINIMP3="$ROOT/components/minimp3"
WAVPACK="$ROOT/components/wavpack"

# Same pins as cmake/vendored.cmake. If you change one, change both --
# CMake verifies a SHA256 per file and will refetch anything this script
# leaves behind that does not match.
MINIMP3_REF=ea99364f61c14656440e8d77e9c233ccf3124633
WAVPACK_REF=5803634a030e2a11dba602ba057b89cc34486c67
WAVPACK_FILES="COPYING include/wavpack.h src/wavpack_local.h
    src/wavpack_version.h src/common_utils.c src/decorr_utils.c
    src/entropy_utils.c src/open_utils.c src/read_words.c src/unpack.c
    src/unpack_floats.c src/unpack_seek.c src/unpack_utils.c"

if [ "${1:-}" = "--revert" ]; then
    rm -f "$MINIMP3/minimp3.h" "$MINIMP3/minimp3_ex.h"
    for f in $WAVPACK_FILES; do rm -f "$WAVPACK/${f##*/}"; done
    echo "removed vendored headers (CMakeLists.txt kept)"
    exit 0
fi

fetch() {
    echo "  $2"
    # 10013: fifteen files, and GitHub answers one with a 503 now and then.
    # Six tries, 1 to 16 s apart; and never half a file under the real name.
    n=1
    until curl -fsSL --connect-timeout 20 "$1" -o "$2.tmp"; do
        if [ "$n" -ge 32 ]; then
            rm -f "$2.tmp"
            echo "could not fetch $1" >&2
            return 1
        fi
        echo "  again in $n s" >&2
        sleep "$n"
        n=$((n * 2))
    done
    mv "$2.tmp" "$2"
}

echo "minimp3 -> components/minimp3/"
mkdir -p "$MINIMP3"
BASE="https://raw.githubusercontent.com/lieff/minimp3/$MINIMP3_REF"
fetch "$BASE/minimp3.h"    "$MINIMP3/minimp3.h"
fetch "$BASE/minimp3_ex.h" "$MINIMP3/minimp3_ex.h"

echo "WavPack -> components/wavpack/"
for f in $WAVPACK_FILES; do
    fetch "https://raw.githubusercontent.com/dbry/WavPack/$WAVPACK_REF/$f" "$WAVPACK/${f##*/}"
done

cat <<'MSG'

Done. These files are gitignored -- do not commit them.

Pinned to commits rather than a branch because minimp3 does not tag
releases, and because an unpinned minimp3 can reintroduce the symbol
collision that components/minimp3/minimp3_prefix.h exists to fix.
MSG
