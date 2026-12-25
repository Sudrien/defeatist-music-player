#!/usr/bin/env python3
"""65 and 66 (10018): MIDI files, into the folder given.

65 is the landmark signal: second s at 220 * 2 ^ (s / 24) Hz, for 12 s, by a
flute, the odd ones bent up a quarter tone. 66 is a tune of eight bars with
eight channels and drums, written for this, as a .kar.
"""
import struct
import sys


def num(v):
    out = [v & 0x7F]
    while v > 0x7F:
        v >>= 7
        out.insert(0, v & 0x7F | 0x80)
    return bytes(out)


def track(events):
    """(tick, bytes), in any order; at one tick notes end before they start."""
    body, at = b"", 0
    for t, e in sorted(events, key=lambda x: (x[0], 0 if x[1][0] >> 4 == 8 else 1)):
        body += num(t - at) + e
        at = t
    body += b"\0\xff\x2f\0"
    return b"MTrk" + struct.pack(">I", len(body)) + body


def meta(kind, data):
    return bytes([0xFF, kind]) + num(len(data)) + data


def write(name, form, div, tracks):
    with open(sys.argv[1] + "/" + name, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, form, len(tracks), div) + b"".join(map(track, tracks)))


# A quarter is half a second.
ev = [(0, meta(3, b"MIDI test")), (0, bytes([0xC0, 73]))]
for s in range(12):
    ev += [(960 * s, bytes([0xE0, 0, 0x50 if s % 2 else 0x40])),
           (960 * s, bytes([0x90, 57 + s // 2, 110])), (960 * (s + 1), bytes([0x80, 57 + s // 2, 64]))]
write("65 midi.mid", 0, 480, [ev])

Q, BAR = 480, 1920
chords = [(45, 60, 64, 69), (41, 60, 65, 69), (36, 60, 64, 67), (43, 59, 62, 67)] * 2
tune = [(76, 3), (74, 1), (72, 2), (69, 2), (72, 3), (74, 1), (77, 4), (76, 2), (79, 2), (76, 4),
        (74, 3), (71, 1), (74, 4), (76, 3), (74, 1), (72, 2), (69, 2), (81, 3), (79, 1), (77, 4),
        (76, 2), (72, 2), (79, 4), (74, 2), (71, 2), (69, 4)]
parts = {ch: [(0, bytes([0xC0 | ch, prog])), (0, bytes([0xB0 | ch, 7, vol])), (0, bytes([0xB0 | ch, 10, pan]))]
         for ch, prog, vol, pan in ((0, 0, 100, 50), (1, 33, 110, 64), (2, 48, 70, 90), (3, 73, 105, 70),
                                    (4, 11, 80, 30), (5, 25, 80, 100), (6, 61, 70, 40))}
drums = []


def note(ch, t, length, key, vel):
    out = drums if ch == 9 else parts[ch]
    out += [(t, bytes([0x90 | ch, key, vel])), (t + length, bytes([0x80 | ch, key, 64]))]


for bar, (bass, *three) in enumerate(chords):
    t = bar * BAR
    for i in range(8):
        note(1, t + i * Q // 2, Q // 2 - 20, bass + (12 if i % 4 == 3 else 0), 100)
        note(9, t + i * Q // 2, 20, 46 if i == 7 else 42, 90 if i % 2 == 0 else 60)
        note(4, t + i * Q // 2, Q, three[i % 3] + 12, 70)
    for i in (0, 2):
        note(9, t + i * Q, 20, 36, 115)
        note(9, t + (i + 1) * Q, 20, 38, 105)
    for k in three:
        note(2, t, BAR - 10, k, 80)
        for i in (0, 3, 5):
            note(0, t + i * Q // 2, Q // 2, k, 85)
        for i in range(4):
            note(5, t + i * Q + Q // 2, Q // 3, k, 75)
        if bar >= 4:
            note(6, t, Q * 3, k, 90)
note(9, 0, 20, 49, 110)
note(9, 4 * BAR, 20, 49, 110)
t = 0
for key, n in tune:
    note(3, t, n * Q // 2 - 15, key, 105)
    t += n * Q // 2
end = len(chords) * BAR
for ch, key in ((1, 45), (0, 57), (0, 64), (2, 60), (3, 81), (9, 49)):
    note(ch, end, BAR, key, 100)
parts[3] += [(Q * 2 + i * 30, bytes([0xB3, 1, min(127, i * 12)])) for i in range(12)]
words = [(0, meta(3, b"Words")), (0, meta(1, b"@KMIDI KARAOKE FILE")), (0, meta(1, b"@TEight Bars")),
         (0, meta(1, b"@TDefeatist test files"))]
write("66 midi-band.kar", 1, Q, [[(0, meta(3, b"Soft karaoke")), (0, meta(0x51, struct.pack(">I", 60000000 // 112)[1:]))],
                                 words, *parts.values(), drums])
