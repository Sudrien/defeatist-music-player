#!/bin/sh
# record-test.sh <build folder> -- the recorder against a made-up USB line
# in (tools/unplug/fakecard.c, needs libasound2-dev), in real time:
#
#  1. four seconds of it are in the file whole and in order, 24 bits of
#     both channels;
#  2. it is pulled out: the recording ends by itself and what there was is
#     kept, also if ALSA goes on listing it;
#  3. of the board's codec, only the left channel.
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
check=$(cd "${1:-$here/build/pc}" && pwd)/record_check
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
cc -O2 -Wall -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound -lm
asoundrc() {    # the codec's type, and whether the USB card is listed
    {
        echo "pcm_type.fakecard { lib \"$t/card.so\" }"
        echo 'pcm.!default { type null }'
        echo "pcm.es8389 { type $1  hint { show on description \"ES8389-Audio, ES8389 HiFi\" } }"
        [ "$2" = no ] || echo 'pcm.fakeusb { type fakecard  hint { show on description "Fake USB Audio" } }'
    } > "$t/.asoundrc"
}
export HOME="$t" FAKECARD_GONE="$t/gone"
command -v ffmpeg > /dev/null || { echo "needs ffmpeg"; exit 1; }

# look <how it should end> <channels> <least seconds>
look() {
    IFS='|' read -r why path rate channels bits lost inputs < "$t/said"
    [ "$why" = "$1" ] && [ "$channels" = "$2" ] && [ "$lost" = 0 ] || { cat "$t/log" "$t/said"; echo "FAIL: $why, $channels channels, $lost ms lost"; exit 1; }
    ffmpeg -v error -i "$path" -f s32le -c:a pcm_s32le "$t/pcm" -y
    python3 -I - "$t/pcm" "$2" "$3" "$rate" <<'PY' || exit 1
import array, sys
a = array.array('i'); a.frombytes(open(sys.argv[1], 'rb').read())
ch, least, rate = int(sys.argv[2]), float(sys.argv[3]), int(sys.argv[4])
left = [v >> 8 for v in a[::ch]]
if any(y - x != 1 for x, y in zip(left, left[1:])): sys.exit('FAIL: samples are missing')
if ch == 2 and any(l != -(r >> 8) for l, r in zip(left, a[1::2])): sys.exit('FAIL: the right channel is not the right one')
if len(left) < least * rate: sys.exit(f'FAIL: only {len(left) / rate:.2f} s')
print(f'ok: {len(left) / rate:.2f} s, {ch} channel(s), every sample')
PY
}
asoundrc null yes
"$check" --live 4 > "$t/said" 2> "$t/log"; look stopped 2 3.6
for listed in no yes; do
    rm -f "$t/gone"; asoundrc null yes
    "$check" --live 8 > "$t/said" 2> "$t/log" & pid=$!
    sleep 3; touch "$t/gone"; asoundrc null $listed
    wait $pid; look gone 2 2
done
rm -f "$t/gone"; asoundrc fakecard no
"$check" --live 2 > "$t/said" 2> "$t/log"; look stopped 1 1.6
