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
server=
trap 'kill $server 2>/dev/null; rm -rf "$t"' EXIT
mkdir -p "$out" "$t/Music/Albums/Seven Seconds Up"
a="$t/Music/Albums/Seven Seconds Up"
cp "$files/05 flac.flac" "$a/01 The Staircase.flac"
cp "$files/06 ogg-vorbis.ogg" "$a/02 A Name a Good Deal Longer than the Screen Is Wide.ogg"
for n in "03 Landing" "04 Banister" "05 The Other Staircase" "06 Attic"; do
    cp "$files/13 flac-short-3s.flac" "$a/$n.flac"
done
cc -O2 -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound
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
shot files    6000 "$album\\n"
shot next     7000 "$album\\nnn"
shot restart  2500 '' keep
shot pause    7500 "$album\\nee d"
shot podcast  5500 '5\n\w\nx\n'
shot radio    2500 '6x'
shot stations 6500 '6xxxxxxx\nkxxk\n'
shot search   3500 '6x\nattic'
shot sleep    7000 "$album\\n7xx\\n"
shot settings 6500 "$album\\n8xc"
shot help     2500 'h'
lang=ja_JP.UTF-8 shot japanese 6500 "$album\\n8xc"
