#!/bin/sh
# check-deb.sh <package> -- that FFmpeg is asked for and not carried: no
# shared library in the package, none of libavcodec's code in a program
# of ours, and the dependency named for what they link.
#
# SPDX-License-Identifier: MIT
set -eu
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
dpkg-deb -x "$1" "$t"
if find "$t" -name '*.so*' -o -name '*.a' | grep .; then echo "FAIL: a library in the package"; exit 1; fi
deps=$(dpkg-deb -f "$1" Depends)
for p in "$t"/usr/bin/*; do
    for l in $(readelf -d "$p" | sed -n 's/.*NEEDED.*\[\(libav[a-z]*\|libswscale\)\.so\.\([0-9]*\)\]/\1\2/p'); do
        case $deps in *"$l"*) ;; *) echo "FAIL: ${p##*/} needs $l, which Depends does not name"; exit 1 ;; esac
        found=1
    done
    if readelf -Ws --dyn-syms "$p" | awk '$7 != "UND" && $8 ~ /^(avcodec|av)_/' | grep .; then
        echo "FAIL: ${p##*/} has FFmpeg's functions in it"; exit 1
    fi
done
[ "${found:-}" ] || { echo "FAIL: nothing links libavcodec, so it is built in or missing"; exit 1; }
echo "ok: $deps"
