#!/bin/sh
# bluealsa-test.sh <build folder> -- that the output goes to a speaker that
# bluez-alsa has: bluetooth_check --serve lists one on a bus of its own, and
# an ALSA device by bluez-alsa's name (tools/unplug/fakecard.c, needs
# libasound2-dev) takes the sound. Then the speaker goes, and it pauses.
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
build=$(cd "${1:-$here/build/pc}" && pwd)
t=$(mktemp -d)
pid= bus= bluez=
trap 'kill $pid $bus $bluez 2>/dev/null || true; rm -rf "$t"' EXIT
cc -O2 -Wall -DPIC -shared -fPIC -o "$t/card.so" "$here/tools/unplug/fakecard.c" -lasound
mkdir "$t/music"
cat > "$t/.asoundrc" <<RC
pcm_type.fakecard { lib "$t/card.so" }
pcm.!default { type null }
pcm.es8389 { type null  hint { show on description "ES8389-Audio, ES8389 HiFi" } }
pcm.bluealsa {
    @args [ DEV PROFILE ]
    @args.DEV { type string default "none" }
    @args.PROFILE { type string default "none" }
    type fakecard
    hint { show on description "Bluetooth Audio Hub" }
}
RC
export HOME="$t" DEFEATIST_LOG=3 FAKECARD_GONE="$t/gone" FAKECARD_OUT="$t/heard" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$t/bus"
cat > "$t/bus.conf" <<BUS
<busconfig><type>system</type><listen>$DBUS_SYSTEM_BUS_ADDRESS</listen><auth>EXTERNAL</auth><policy context="default">
<allow user="*"/><allow own="*"/><allow send_type="method_call"/><allow receive_type="method_call"/><allow send_type="signal"/>
<allow receive_type="signal"/><allow send_requested_reply="true"/><allow receive_requested_reply="true"/></policy></busconfig>
BUS
dbus-daemon --nofork --config-file="$t/bus.conf" 2> /dev/null &
bus=$!
while [ ! -S "$t/bus" ]; do sleep 0.1; done
"$build/bluetooth_check" --serve bluealsa &
bluez=$!
sleep 0.5
python3 -I - "$t" <<'PY'
import random, sys, wave
random.seed(6)
for i, (rate, sec) in enumerate([(44100, 2), (48000, 2), (44100, 60)]):
    with wave.open(f'{sys.argv[1]}/music/{i + 1}.wav', 'wb') as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate)
        w.writeframes(b''.join(random.randrange(1, 9000).to_bytes(2, 'little') for _ in range(2 * rate * sec)))
PY
stdbuf -oL "$build/defeatist_play" -v 100 "$t/music" > "$t/log" 2>&1 < /dev/null &
pid=$!
sleep 7
grep -q 'Bluetooth:bluealsa:DEV=00:00:00:00:00:02,PROFILE=a2dp' "$t/log" || { cat "$t/log"; echo "FAIL: not played to bluez-alsa's"; exit 1; }
kill "$bluez"
touch "$t/gone"
for _ in $(seq 40); do grep -q paused "$t/log" && break; sleep 0.1; done
grep -q paused "$t/log" || { cat "$t/log"; echo "FAIL: not paused when it went"; exit 1; }
python3 -I - "$t" <<'PY' || { cat "$t/log"; exit 1; }
import array, sys, wave
t = sys.argv[1]
want = array.array('h')
for i in (1, 2, 3):
    with wave.open(f'{t}/music/{i}.wav') as w: want.frombytes(w.readframes(w.getnframes()))
heard = open(f'{t}/heard', 'rb').read()
got = array.array('i'); got.frombytes(heard[:len(heard) // 4 * 4])
got = [v >> 16 for v in got if v]
n = 2 * 2 * (44100 + 48000)
if len(got) < n or got[:n] != list(want[:n]): sys.exit(f'FAIL: {len(got)} samples, and the first two tracks are not whole in them')
print(f'ok: played to bluez-alsa\'s, {n // 2} frames as in the files, and paused when it went')
PY
