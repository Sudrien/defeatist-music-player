#!/bin/sh
# mpd-test.sh [build folder] -- the Tab5's mpdcheck.py, every verb, against
# the app itself with no window and the unplug test's made-up card, so that
# tracks take the time they take. Needs libasound2-dev, python3 and ffmpeg.
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
app=$(cd "${1:-$here/build/pc}" && pwd)/defeatist
t=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null || true; rm -rf "$t"' EXIT
cc -O2 -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound -lm
cat > "$t/.asoundrc" <<ASOUND
pcm_type.fakecard { lib "$t/card.so" }
pcm.!default { type null }
pcm.es8389 { type fakecard  hint { show on description "ES8389-Audio, ES8389 HiFi" } }
ASOUND
a="$t/Music/Stairs"
mkdir -p "$a" "$t/.config/defeatist"
ffmpeg -v error -f lavfi -i testsrc=size=300x300:duration=1 -frames:v 1 "$a/cover.png"
for i in 1 2 3 4; do
    ffmpeg -v error -f lavfi -i "sine=frequency=$((200 * i)):duration=40" -i "$a/cover.png" -map 0 -map 1 -c:v copy \
        -disposition:v attached_pic -metadata title="Étude $i" -metadata artist=Banister -metadata album=Stairs \
        -metadata album_artist=Various -metadata genre=Jazz -metadata date=2001 -metadata track="$i" -metadata disc=1 "$a/0$i Étude.flac"
done
port=$((20000 + $$ % 20000))
printf 'mpd=1\nmpd_port=%s\n' "$port" > "$t/.config/defeatist/settings"
echo 127.0.0.1 > "$t/.config/defeatist/mpd_addresses"
env HOME="$t" XDG_CONFIG_HOME= SDL_VIDEODRIVER=dummy "$app" > "$t/log" 2>&1 &
pid=$!
# The library begins ten seconds after its folder is there. Then a queue to
# be put back.
python3 - "$port" <<'PY'
import socket, sys, time
for _ in range(60):
    time.sleep(1)
    try:
        s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), 5)
    except OSError:
        continue
    f = s.makefile("rwb", 0)
    f.readline()
    f.write(b'command_list_begin\nclear\nadd "sd/Stairs"\nplay 0\ncommand_list_end\n')
    if f.readline().startswith(b"OK"):
        time.sleep(1)
        sys.exit()
sys.exit("the library did not come")
PY
python3 "$here/../m5tab5/tools/mpdcheck.py" 127.0.0.1 --port "$port" --destructive --reindex | grep -v '^ *ok ' || true
python3 "$here/../m5tab5/tools/mpdcheck.py" 127.0.0.1 --port "$port" --destructive > /dev/null
kill "$pid"
wait "$pid" && echo "all ok, and it ended"
pid=
