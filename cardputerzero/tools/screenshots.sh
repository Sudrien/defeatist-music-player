#!/bin/sh
# screenshots.sh [build folder] [out folder] -- the app's pages, from the
# PC build with no window (SDL's dummy driver): keys typed by
# DEFEATIST_KEYS, and sound taken in real time by the unplug test's
# made-up card under the board's codec's name. Needs libasound2-dev.
# The music is test_audio_files' under made-up names.
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
app=$(cd "${1:-$here/build/pc}" && pwd)/defeatist
out=${2:-$here/screenshot}
files=$here/../m5tab5/test_audio_files
t=$(mktemp -d)
server= bus= bluez= nm=
trap 'kill $server $bus $bluez $nm 2>/dev/null; rm -rf "$t"' EXIT
mkdir -p "$out" "$t/Music/Albums/Seven Seconds Up"
a="$t/Music/Albums/Seven Seconds Up"
cp "$files/06 ogg-vorbis.ogg" "$a/02 A Name a Good Deal Longer than the Screen Is Wide.ogg"
for n in "03 Landing" "04 Banister" "05 The Other Staircase" "06 Attic"; do
    cp "$files/13 flac-short-3s.flac" "$a/$n.flac"
done
mkdir "$t/Music/Serenades"
for n in "01_-_Mozart_-_Eine_Kleine_Nachtmusik_-_1_Allegro" "02_-_Mozart_-_Eine_Kleine_Nachtmusik_-_2_Romanze" \
         "03_-_Handel_-_Entrance_of_the_Queen_of_Sheba" "04_-_Elgar_-_Serenade_for_Strings" "05_-_Dvorak_-_Serenade" "06_-_Suk_-_Serenade"; do
    cp "$files/13 flac-short-3s.flac" "$t/Music/Serenades/The_Banister_Chamber_Orchestra_-_$n.flac"
done
# A track with a shape: verses, choruses, a break, an end. Then its cover:
# stairs, going up.
python3 - "$a/01 The Staircase.wav" <<'PY'
import array, math, random, sys, wave
random.seed(7)
rate, parts = 8000, [(8, .18), (22, .42), (18, .8), (20, .45), (18, .85), (10, .2), (26, .95), (12, .3)]
pcm = array.array("h")
for sec, loud in parts:
    for beat in range(sec * 2):
        hit = loud * random.uniform(.6, 1)
        for i in range(rate // 2):
            pcm.append(int(32000 * hit * (.35 + .65 * math.exp(-i / 900)) * math.sin(i * (.2 + beat % 4 * .05))))
with wave.open(sys.argv[1], "wb") as f:
    f.setparams((1, 2, rate, 0, "NONE", ""))
    f.writeframes(pcm.tobytes())
PY
python3 - "$a/Cover.png" <<'PY'
import struct, sys, zlib
N = 480
rows = b""
for y in range(N):
    rows += b"\0"
    for x in range(N):
        step = x // 60
        top = N - 60 - step * 48
        if y >= top: c = (214 - step * 12, 92 + step * 10, 70 + step * 14) if y < top + 12 else (60 + step * 8, 38, 72)
        elif (x - 350) ** 2 + (y - 0) ** 2 < 4900: c = (250, 220, 150)
        else: c = (24 + y // 8, 30 + y // 10, 66 + y // 6)
        rows += bytes(c)
chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", N, N, 8, 2, 0, 0, 0)) +
                              chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
PY
cc -O2 -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound -lm
cat > "$t/.asoundrc" <<ASOUND
pcm_type.fakecard { lib "$t/card.so" }
pcm.!default { type null }
pcm.es8389 { type fakecard  hint { show on description "ES8389-Audio, ES8389 HiFi" } }
ASOUND

python3 "$here/tools/radio_server.py" "$files/03 mp3-cbr-noxing.mp3" "$t/port" 2> "$t/counted" &
server=$!
while [ ! -s "$t/port" ]; do sleep 0.1; done
DEFEATIST_DIRECTORY=http://127.0.0.1:$(cat "$t/port")
DEFEATIST_PODCASTINDEX=$DEFEATIST_DIRECTORY
export DEFEATIST_DIRECTORY DEFEATIST_PODCASTINDEX
# A car and a speaker, of bluetooth_check's making, on a bus of our own.
DBUS_SYSTEM_BUS_ADDRESS=unix:path=$t/bus
export DBUS_SYSTEM_BUS_ADDRESS
cat > "$t/bus.conf" <<BUS
<busconfig><type>system</type><listen>$DBUS_SYSTEM_BUS_ADDRESS</listen><auth>EXTERNAL</auth><policy context="default">
<allow user="*"/><allow own="*"/><allow send_type="method_call"/><allow receive_type="method_call"/><allow send_type="signal"/>
<allow receive_type="signal"/><allow send_requested_reply="true"/><allow receive_requested_reply="true"/></policy></busconfig>
BUS
dbus-daemon --nofork --config-file="$t/bus.conf" 2> /dev/null &
bus=$!
while [ ! -S "$t/bus" ]; do sleep 0.1; done
"${app%/*}/bluetooth_check" --serve &
bluez=$!
# And a NetworkManager, of hotspot_check's.
"${app%/*}/hotspot_check" --serve &
nm=$!
mkdir -p "$t/Podcasts/The Handrail"
printf 'url %s/feed\nThe Handrail\n' "$DEFEATIST_DIRECTORY" > "$t/Podcasts/The Handrail/.podcast"

# shot <name> <ms> <keys> [keep]: keep the settings of the one before
lang=C
shot() {
    [ "${4:-}" = keep ] || rm -rf "$t/.config"
    rm -rf "$t/Pictures"
    env LC_ALL= LC_MESSAGES= LANG="$lang" HOME="$t" XDG_CONFIG_HOME= SDL_VIDEODRIVER=dummy DEFEATIST_KEYS="$3" DEFEATIST_SHOT_MS="$2" \
        timeout 60 "$app" > "$t/log" 2>&1 || { tail -n 20 "$t/log"; echo "$1: the app failed"; exit 1; }
    mv "$t"/Pictures/Screenshots/*.png "$out/$1.png"
    echo "$1"
}
album='\n\n\n'      # Music, Albums, the album
shot files    4500 "$album\\nv"
shot playing  9000 "$album\\neeeee"
shot alike    4500 '\nx\nxx'
shot podcast  5500 '5\n\w\nvx\n'
shot key      3000 '5xxxxxx'
shot radio    2500 '6x'
shot stations 6500 '6xxxxxxxx\nkxxk'
shot listening 22000 '6xxxxxxxx\n\n'
shot search   3500 '6x\nattic'
FAKECARD_TONE=1 shot record 7000 '7\w\n'
shot settings 4500 "$album\\nv8xcc"
shot bluetooth 9900 '8xxxxxxxx\nx\n\w\w\wxxxxxx\n\w'
shot hotspot  9000 '8xxxxxxxxxxx\n\n'
shot fx       7000 "$album\\n39cxcxcxxcc"
shot help     2000 'h'
lang=ja_JP.UTF-8 shot japanese 4500 "$album\\n8xc"
