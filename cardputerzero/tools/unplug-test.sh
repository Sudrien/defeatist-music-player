#!/bin/sh
# unplug-test.sh <build folder> -- the output against a made-up USB sound
# card (tools/unplug/fakecard.c, needs libasound2-dev), in real time:
#
#  1. two tracks at 44.1 kHz and one at 48 arrive at the card whole, in
#     order, sample for sample, through one change of rate;
#  2. the card is pulled out while playing: within a second the player has
#     paused, and SIGTERM still ends it;
#  3. the same with the card still listed, as ALSA can leave it.
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
play=$(cd "${1:-$here/build/pc}" && pwd)/defeatist_play
t=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill -9 "$pid" 2>/dev/null || true; rm -rf "$t"' EXIT
cc -O2 -Wall -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound -lm
mkdir "$t/snd" "$t/music"

asoundrc() {    # listed or not
    {
        echo "pcm_type.fakecard { lib \"$t/card.so\" }"
        echo 'pcm.!default { type null }'
        echo 'pcm.es8389 { type null  hint { show on description "ES8389-Audio, ES8389 HiFi" } }'
        [ "$1" = no ] || echo 'pcm.fakeusb { type fakecard  hint { show on description "Fake USB Audio" } }'
    } > "$t/.asoundrc"
}
export HOME="$t" DEFEATIST_SND_DIR="$t/snd" DEFEATIST_LOG=3 FAKECARD_GONE="$t/gone" FAKECARD_OUT="$t/heard"

python3 -I - "$t" <<'PY'
import random, sys, wave
t = sys.argv[1]
random.seed(5)
for i, (rate, n) in enumerate([(44100, 60000), (44100, 33333), (48000, 50000)]):
    # no sample 0, so that silence around the sound can be told from it
    pcm = b''.join((random.randrange(1, 9000)).to_bytes(2, 'little') for _ in range(2 * n))
    with wave.open(f'{t}/music/{i + 1}.wav', 'wb') as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate); w.writeframes(pcm)
PY

asoundrc yes
timeout 30 "$play" -v 100 "$t/music" > "$t/log" 2>&1 </dev/null || { cat "$t/log"; echo "FAIL: did not end"; exit 1; }
python3 -I - "$t" <<'PY' || { cat "$t/log"; exit 1; }
import array, sys, wave
t = sys.argv[1]
want = array.array('h')
for i in (1, 2, 3):
    with wave.open(f'{t}/music/{i}.wav') as w: want.frombytes(w.readframes(w.getnframes()))
got = array.array('i'); got.frombytes(open(f'{t}/heard', 'rb').read())
got = [v >> 16 for v in got if v]
if got != list(want):
    k = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), min(len(got), len(want)))
    sys.exit(f'FAIL: the card got {len(got)} samples of {len(want)}, the same up to {k}')
print(f'ok: {len(want) // 2} frames, as in the files')
PY

python3 -I - "$t" <<'PY'
import sys, wave
with wave.open(f'{sys.argv[1]}/music/1.wav', 'wb') as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100); w.writeframes(b'\1\1\1\1' * 44100 * 60)
PY
ms() { date +%s%3N; }
unplug() {      # still listed afterwards?
    rm -f "$t/gone" "$t/heard"
    asoundrc yes
    touch "$t/snd/pcmC1D0p"
    stdbuf -oL "$play" "$t/music" > "$t/log" 2>&1 </dev/null &
    pid=$!
    sleep 2
    grep -q 'USB, Fake' "$t/log" || { cat "$t/log"; echo "FAIL: never played to the card"; exit 1; }
    t0=$(ms)
    touch "$t/gone"
    asoundrc "$1"
    [ "$1" = yes ] || rm "$t/snd/pcmC1D0p"
    until grep -q paused "$t/log"; do
        [ $(($(ms) - t0)) -lt "$2" ] || { cat "$t/log"; echo "FAIL (listed: $1): not paused in $2 ms"; exit 1; }
        sleep 0.02
    done
    took=$(($(ms) - t0))
    kill "$pid"
    sleep 1
    if kill -0 "$pid" 2>/dev/null; then echo "FAIL (listed: $1): still running after SIGTERM"; exit 1; fi
    pid=
    echo "ok (still listed: $1): paused after $took ms"
}
unplug no 1000
unplug yes 2500
